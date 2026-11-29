/*
 * platform.c -- the platform layer of the native build (see platform.h): threads, message queues and events, the audio
 * interface, controllers, rumble and the Controller Pak, all on native objects and host memory. No emulated memory, no N64 address.
 *
 * Threads. libultra schedules by priority: the highest-priority runnable thread runs, equal priorities take turns only when the
 * running one blocks, stops or yields, a started (or re-prioritised) thread of higher priority preempts the caller at once. Waking
 * a thread through a message does not preempt (libultra's osSendMesg only enqueues it). Here every OSThread has a host thread, but
 * a baton under one mutex lets exactly one of them run: g_cur. Every switch happens inside an os* call, in the order the rules
 * above give, so the hand-off order of the audio, game and frame threads is the same on every run and every host. The host
 * program's own thread is registered the first time any thread call is made: id 0, priority 0 (the idle thread).
 *
 * Message queues keep the semantics of game/core/os_shim.c: send appends, jam prepends, receive pops the oldest, the queue is a
 * ring over the caller's buffer. They add the blocked-thread lists (mtqueue: receivers, fullqueue: senders) and a blocking call
 * parks the thread when another thread can run. When none can (os_shim's single-threaded case, or every other thread is parked),
 * the call returns -1 and warns once, exactly as os_shim does: nothing could ever satisfy it. A message that wakes a thread of
 * higher priority than the sender hands the processor to it at once (libultra's osSendMesg / osRecvMesg dispatch it), and so does
 * starting or re-prioritising a thread.
 *
 * Hardware time. The processor is infinitely fast: time passes only when every thread waits or one busy-waits (hw_tick). The
 * next hardware event is then delivered in this order: the completion of a started RSP task (a graphics task's RDP part completes
 * right after), the SI controller read, then the earliest of the end of the AI buffer, the COUNT == COMPARE timer and the VI
 * retrace (1/60 s: COUNT += 781250). The events go through the table of osSetEventMesg like the exception handler's send_mesg.
 * COUNT of field k is the origin plus k * 781250 (clock_set_origin): the PIF boot and the IPL3 have run before the game starts.
 *
 * ROM: 0x8000BE50 osGetThreadId
 * ROM: 0x80006E10 osSetEventMesg
 */
#include "native/platform.h"
#include "native/kernel_view.h"

/* Fiber mode (PLATFORM_FIBERS=1, game/native/fiber.h): every game thread is a fiber on the one host thread that calls kernel_run, and
 * a hand-off is a fiber switch where the threaded build signals a condition variable. The scheduling rules, and so the order of the
 * hand-offs, are the same code in both modes. Fiber mode uses no pthreads (the lock is a no-op: only one context ever runs), and it
 * adds the host boundary kernel_host_yield / kernel_host_resume: the host gets the processor back in the middle of a game thread (the
 * retrace hook) and hands it back later, so a host can step the machine field by field and snapshot it in between. */
#ifndef PLATFORM_FIBERS
#define PLATFORM_FIBERS 0
#endif

#if PLATFORM_FIBERS
#ifdef _WIN32
#error "PLATFORM_FIBERS: fiber_native.c has no Windows x64 context switch"
#endif
#include "native/fiber.h"
#else
#include <pthread.h>
#endif
#include <stdint.h>
#include <stdio.h>
#if defined(__x86_64__) || defined(__i386__)
#include <xmmintrin.h>
#endif
#include <stdlib.h>
#include <string.h>

/* ======================================================================== scheduler */
#if PLATFORM_FIBERS
#define FIBER_STACK_BYTES (1024u * 1024u)       /* a game thread's stack (fiber.h: at least FIBER_STACK_MIN) */
_Static_assert(FIBER_STACK_BYTES >= FIBER_STACK_MIN, "game-thread fiber stacks below the fiber.h minimum");
typedef struct HostT {
    Fiber fiber;
    unsigned char *stack;                       /* [stack, stack + FIBER_STACK_BYTES), made on the first launch and kept */
    int launched;
    const char *stack_mark;                     /* the host's record only: an address on the host's stack, taken in kernel_run */
} HostT;
#else
typedef struct HostT {
    pthread_t th;
    pthread_cond_t cv;
    int launched;
#ifdef _WIN32
    unsigned long long stack_lo, stack_hi;   /* the thread's host stack [lo, hi), recorded by thread_main (on_host_stack) */
#endif
} HostT;
#endif
#ifdef _WIN32
static void stack_record(HostT *h);
#endif

#define MAX_THREADS 64
#if PLATFORM_FIBERS
#define kernel_lock() ((void)0)
#define kernel_unlock() ((void)0)
/* the scheduler's records live in this pool, not on the host heap, so a snapshot of the program's static data holds them */
static HostT g_host_pool[MAX_THREADS];
static int g_host_pool_used;
static OSThread *g_host_yielder;                /* the thread that gave the processor to the host (kernel_host_yield) */
#else
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
#define kernel_lock() pthread_mutex_lock(&g_mu)
#define kernel_unlock() pthread_mutex_unlock(&g_mu)
static pthread_cond_t g_done_cv = PTHREAD_COND_INITIALIZER;
#endif
static OSThread *g_all[MAX_THREADS];
static int g_nall;
static OSThread *g_cur;
static OSThread g_main;
static HostT g_main_host;
static uint64_t g_seq;
static int g_inited;
static int g_halted;
static int32_t g_slots;
static KernelHooks g_hooks;

void kernel_set_hooks(const KernelHooks *h)
{
    kernel_lock();
    if (h) g_hooks = *h; else memset(&g_hooks, 0, sizeof g_hooks);
    kernel_unlock();
}

static HostT *host_of(OSThread *t)
{
    if (!t->host) {
#if PLATFORM_FIBERS
        if (g_host_pool_used >= MAX_THREADS) { fprintf(stderr, "platform: more than %d thread records\n", MAX_THREADS); abort(); }
        HostT *h = &g_host_pool[g_host_pool_used++];
        memset(h, 0, sizeof *h);
#else
        HostT *h = (HostT *)calloc(1, sizeof *h);
        if (!h) abort();
        pthread_cond_init(&h->cv, NULL);
#endif
        t->host = h;
    }
    return (HostT *)t->host;
}

static void reg(OSThread *t)
{
    for (int i = 0; i < g_nall; i++) if (g_all[i] == t) return;
    if (g_nall >= MAX_THREADS) { fprintf(stderr, "platform: more than %d threads\n", MAX_THREADS); abort(); }
    g_all[g_nall++] = t;
}

static void unreg(OSThread *t)
{
    for (int i = 0; i < g_nall; i++)
        if (g_all[i] == t) { g_all[i] = g_all[--g_nall]; return; }
}

static void ensure_init(void)       /* called with g_mu held */
{
    if (g_inited) return;
    g_inited = 1;
    memset(&g_main, 0, sizeof g_main);
    g_main.state = OS_STATE_RUNNING;
    g_main.slot = -1;
    g_main.id = 0;
    g_main.priority = 0;
    g_main.seq = ++g_seq;
    g_main_host.launched = 1;
#if PLATFORM_FIBERS
    fiber_main_init(&g_main_host.fiber, NULL, 0);   /* the host's own context (the Emscripten backend keeps its own buffer) */
#else
    pthread_cond_init(&g_main_host.cv, NULL);
#endif
    g_main.host = &g_main_host;
    reg(&g_main);
    g_cur = &g_main;
}

static OSThread *pick(void)         /* highest priority, then the one that became runnable first */
{
    OSThread *best = NULL;
    for (int i = 0; i < g_nall; i++) {
        OSThread *t = g_all[i];
        if (t->state != OS_STATE_RUNNABLE && t->state != OS_STATE_RUNNING) continue;
        if (!best || t->priority > best->priority || (t->priority == best->priority && t->seq < best->seq)) best = t;
    }
    return best;
}

/* records-only mode (kernel_records_only; the differential harness): the threads are records of a recorded state that no host thread runs. A message still
 * wakes a parked record (its state becomes runnable), but nothing is dispatched and no caller blocks: a blocking call that cannot complete answers -1 */
static int g_records_only;

static int other_runnable(OSThread *me)
{
    if (g_records_only) return 0;
    for (int i = 0; i < g_nall; i++)
        if (g_all[i] != me && g_all[i]->state == OS_STATE_RUNNABLE) return 1;
    return 0;
}

/* wait-queue lists: by priority, FIFO among equals; the head is the thread that gets the next message */
static void q_push(OSThread **head, OSThread *t)
{
    OSThread **pp = head;
    while (*pp && (*pp)->priority >= t->priority) pp = &(*pp)->next;
    t->next = *pp;
    *pp = t;
}
static OSThread *q_pop(OSThread **head)
{
    OSThread *t = *head;
    if (t) { *head = t->next; t->next = NULL; }
    return t;
}
static void q_remove(OSThread **head, OSThread *t)
{
    for (OSThread **pp = head; *pp; pp = &(*pp)->next)
        if (*pp == t) { *pp = t->next; t->next = NULL; return; }
}

static int q_has(OSThread *head, OSThread *t)
{
    for (; head; head = head->next) if (head == t) return 1;
    return 0;
}

#if PLATFORM_FIBERS
static void thread_main(void *p);
#else
static void *thread_main(void *p);
#endif

/* make n the running thread; g_mu held. Threaded: n's host thread is started or signalled. Fibers: n's fiber is made on its first
 * launch, and the caller switches to it (hand_over). */
static void dispatch(OSThread *n)
{
    HostT *h = host_of(n);
    g_cur = n;
    n->state = OS_STATE_RUNNING;
    if (!h->launched) {
        h->launched = 1;
        n->flags &= (uint16_t)~OS_FLAG_EXITED;
#if PLATFORM_FIBERS
        if (!h->stack && !(h->stack = (unsigned char *)malloc(FIBER_STACK_BYTES))) { perror("platform: fiber stack"); abort(); }
        fiber_create(&h->fiber, h->stack, FIBER_STACK_BYTES, thread_main, n);
#else
        if (pthread_create(&h->th, NULL, thread_main, n) != 0) { perror("pthread_create"); abort(); }
        pthread_detach(h->th);
#endif
    }
#if !PLATFORM_FIBERS
    else {
        pthread_cond_signal(&h->cv);
    }
#endif
}

#if PLATFORM_FIBERS
/* the processor goes from the context `me` runs in to n, which dispatch made the running thread; returns when it is back at me
 * (never, when me exited) */
static void hand_over(OSThread *me, OSThread *n)
{
    fiber_switch(&host_of(me)->fiber, &host_of(n)->fiber);
}
#endif

/* every thread parked on a queue forever: wake the best one with -1 (the os_shim answer) */
static OSThread *deadlock_break(void)
{
    OSThread *best = NULL;
    for (int i = 0; i < g_nall; i++) {
        OSThread *t = g_all[i];
        if (t->state != OS_STATE_WAITING) continue;
        if (!best || t->priority > best->priority || (t->priority == best->priority && t->seq < best->seq)) best = t;
    }
    if (best) {
        OSMesgQueue *mq = best->queue;
        if (mq) { q_remove(&mq->mtqueue, best); q_remove(&mq->fullqueue, best); }
        best->queue = NULL;
        best->wake = -1;
        best->state = OS_STATE_RUNNABLE;
        best->seq = ++g_seq;
    }
    return best;
}

/* The caller holds the baton and has set its own state (RUNNING stays RUNNING: it competes; anything else: it gave up the CPU).
 * Switches to the best thread and, unless the caller exited, parks the caller until the baton comes back. g_mu held. */
static void resched(OSThread *me, int exited)
{
    OSThread *n = pick();
    if (!n) n = deadlock_break();
    if (!n) { g_cur = NULL; return; }
    if (n == me) { me->state = OS_STATE_RUNNING; g_cur = me; return; }
    if (me->state == OS_STATE_RUNNING) { me->state = OS_STATE_RUNNABLE; me->seq = ++g_seq; }
    if (g_hooks.thread_save && !exited) g_hooks.thread_save(me);
    dispatch(n);
#if PLATFORM_FIBERS
    hand_over(me, n);                   /* an exited thread's fiber is never switched to again: this does not return then */
#else
    if (exited) return;
    HostT *mh = host_of(me);
    while (g_cur != me) pthread_cond_wait(&mh->cv, &g_mu);
#endif
    if (g_hooks.thread_load) g_hooks.thread_load(me);
}

/* the caller (running) yields to a runnable thread of higher priority, if any (libultra: osStartThread, osSetThreadPri, a message
 * that wakes a waiter). g_mu held. */
static void preempt_check(void)
{
    OSThread *me = g_cur;
    OSThread *h = NULL;
    if (g_records_only) return;
    if (!me) return;
    for (int i = 0; i < g_nall; i++) {
        OSThread *t = g_all[i];
        if (t->state != OS_STATE_RUNNABLE) continue;
        if (!h || t->priority > h->priority || (t->priority == h->priority && t->seq < h->seq)) h = t;
    }
    if (h && h->priority > me->priority) resched(me, 0);
}

/* ROM: 0x800049F0 __setfpcsr (fpu_set_fcsr): see platform.h. The host mode is per host thread, as the FCSR is per OSThread (libultra saves it
 * in the thread context). */
/* FPU_KEEP_DENORMALS=1 (a measurement build, web/README.md "Determinism"): the host keeps denormals whatever FS says, as a Wasm
 * host must; comparing its whole-state hashes with the normal build's shows whether a session ever meets a denormal. */
#ifndef FPU_KEEP_DENORMALS
#define FPU_KEEP_DENORMALS 0
#endif
void fpu_set_fcsr(uint32_t fcsr)
{
    int fs = (fcsr >> 24) & 1;
#if FPU_KEEP_DENORMALS
    fs = 0;
#endif
#if defined(__aarch64__)
    uint64_t fpcr;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    fpcr = fs ? (fpcr | (UINT64_C(1) << 24)) : (fpcr & ~(UINT64_C(1) << 24));     /* FPCR.FZ */
    __asm__ volatile("msr fpcr, %0" : : "r"(fpcr));
#elif defined(__x86_64__) || defined(__i386__)
    unsigned csr = _mm_getcsr();
    csr = fs ? (csr | 0x8040u) : (csr & ~0x8040u);                                  /* MXCSR FTZ (bit 15) and DAZ (bit 6) */
    _mm_setcsr(csr);
#else
    (void)fs;                                   /* no flush-to-zero control on this host (wasm): denormals are kept */
#endif
}

/* the body of every game thread: threaded, the host thread waits for the baton first; with fibers the fiber starts when it gets it.
 * A fiber's body never returns (fiber.h): it ends in the switch away of resched(t, 1). */
#if PLATFORM_FIBERS
static void thread_main(void *p)
#else
static void *thread_main(void *p)
#endif
{
    OSThread *t = (OSThread *)p;
    HostT *h = host_of(t);
    kernel_lock();
#ifdef _WIN32
    stack_record(h);
#endif
#if !PLATFORM_FIBERS
    while (g_cur != t) pthread_cond_wait(&h->cv, &g_mu);
#endif
    if (g_hooks.thread_start) g_hooks.thread_start(t);
    kernel_unlock();
    fpu_set_fcsr(FCSR_THREAD_START);        /* the FCSR osCreateThread gives every thread (platform.h) */
    t->entry(t->arg);
    kernel_lock();
    t->state = OS_STATE_STOPPED;
    t->flags |= OS_FLAG_EXITED;
    h->launched = 0;
    resched(t, 1);
#if PLATFORM_FIBERS
    fprintf(stderr, "platform: an exited thread's fiber was resumed\n");
    abort();
#else
    kernel_unlock();
    return NULL;
#endif
}

OSThread *kernel_thread_current(void)
{
    kernel_lock();
    ensure_init();
    OSThread *t = g_cur;
    kernel_unlock();
    return t;
}

void osCreateThread(OSThread *t, int32_t id, void (*entry)(void *), void *arg, void *stack_top, int32_t pri)
{
    (void)stack_top;                    /* the host thread has its own stack: no emulated frame */
    kernel_lock();
    ensure_init();
    void *host = t->host;                           /* the scheduler's record survives a re-create */
    int32_t slot = host ? t->slot : g_slots++;      /* so does the slot: the order the threads were first created in */
    memset(t, 0, sizeof *t);
    t->host = host;
    t->slot = slot;
    t->id = id;
    t->priority = pri;
    t->entry = entry;
    t->arg = arg;
    t->state = OS_STATE_STOPPED;
    reg(t);
    kernel_unlock();
}

/* The switch points of the kernel (osRecvMesg, osSendMesg, osJamMesg, osStartThread, osSetThreadPri, osStopThread, osDestroyThread, osYieldThread): the
 * places where the baton can leave the calling thread (kernel_view.h). The diffcheck harness replays there what other threads wrote at that point of a
 * recording (its switch events); the game leaves the hook unset. */
void (*switch_hook)(SwitchPoint point);
OSMesgQueue *switch_queue;
#define SWITCH_POINT(point) do { if (switch_hook) switch_hook(point); } while (0)

void osStartThread(OSThread *t)
{
    kernel_lock();
    ensure_init();
    if (t->state == OS_STATE_STOPPED) {
        if (t->queue) {
            t->state = OS_STATE_WAITING;            /* it was parked on a queue when stopped */
        } else {
            t->state = OS_STATE_RUNNABLE;
            t->seq = ++g_seq;
            preempt_check();
        }
    }
    kernel_unlock();
    SWITCH_POINT(SWITCH_START_THREAD);
}

void osStopThread(OSThread *t)
{
    kernel_lock();
    ensure_init();
    OSThread *me = g_cur;
    if (!t) t = me;
    if (t->state == OS_STATE_STOPPED) { kernel_unlock(); SWITCH_POINT(SWITCH_STOP_THREAD); return; }
    int was_running = t == me;
    t->state = OS_STATE_STOPPED;
    if (was_running) resched(me, 0);                /* returns when started again */
    kernel_unlock();
    SWITCH_POINT(SWITCH_STOP_THREAD);
}

void osDestroyThread(OSThread *t)
{
    kernel_lock();
    ensure_init();
    OSThread *me = g_cur;
    if (!t) t = me;
    if (t->queue) { q_remove(&t->queue->mtqueue, t); q_remove(&t->queue->fullqueue, t); t->queue = NULL; }
    t->state = OS_STATE_STOPPED;
    if (t == me) {
        t->flags |= OS_FLAG_EXITED;
        host_of(t)->launched = 0;
        unreg(t);
        resched(t, 1);
#if PLATFORM_FIBERS
        fprintf(stderr, "platform: a destroyed thread's fiber was resumed\n");
        abort();
#else
        kernel_unlock();
        if (t != &g_main) pthread_exit(NULL);
        return;
#endif
    }
    unreg(t);
    kernel_unlock();
    SWITCH_POINT(SWITCH_DESTROY_THREAD);
}

void osYieldThread(void)
{
    kernel_lock();
    ensure_init();
    OSThread *me = g_cur;
    me->seq = ++g_seq;                              /* behind its equals */
    resched(me, 0);
    kernel_unlock();
    SWITCH_POINT(SWITCH_YIELD_THREAD);
}

int32_t osGetThreadId(OSThread *t)
{
    if (!t) t = kernel_thread_current();
    return t->id;
}

int32_t osGetThreadPri(OSThread *t)
{
    if (!t) t = kernel_thread_current();
    return t->priority;
}

void osSetThreadPri(OSThread *t, int32_t pri)
{
    kernel_lock();
    ensure_init();
    OSThread *me = g_cur;
    if (!t) t = me;
    if (t->priority == pri) { kernel_unlock(); SWITCH_POINT(SWITCH_SET_THREAD_PRI); return; }
    t->priority = pri;
    if (t->queue) {                                 /* a wait queue is ordered by priority: re-insert */
        OSMesgQueue *mq = t->queue;
        OSThread **list = q_has(mq->mtqueue, t) ? &mq->mtqueue : &mq->fullqueue;
        q_remove(list, t);
        q_push(list, t);
    }
    preempt_check();
    kernel_unlock();
    SWITCH_POINT(SWITCH_SET_THREAD_PRI);            /* a switch point on every path, as the unchanged priority's */
}

/* ======================================================================== message queues */
/* the queues made so far, in the order of their first creation (kernel_queues; the scheduling never reads it) */
#define MAX_QUEUES 128
static OSMesgQueue *g_queues[MAX_QUEUES];
static int g_nqueues;

void osCreateMesgQueue(OSMesgQueue *mq, OSMesg *msg, int32_t count)
{
    int known = 0;
    for (int i = 0; i < g_nqueues; i++) known |= g_queues[i] == mq;
    if (!known && g_nqueues < MAX_QUEUES) g_queues[g_nqueues++] = mq;
    mq->mtqueue = NULL;
    mq->fullqueue = NULL;
    mq->validCount = 0;
    mq->first = 0;
    mq->msgCount = count;
    mq->msg = msg;
}

static void warn_block(const char *op)
{
    static int once[2];
    int i = op[0] == 's' ? 0 : 1;
    if (!once[i]) {
        once[i] = 1;
        fprintf(stderr, "platform: %s with OS_MESG_BLOCK would block forever (no other thread can run); returning -1\n", op);
    }
}

/* park the calling thread on a list of mq; returns 0 when woken by the other side, -1 when woken by a deadlock break. g_mu held */
static int park(OSMesgQueue *mq, OSThread **list)
{
    OSThread *me = g_cur;
    me->wake = 0;
    me->queue = mq;
    me->state = OS_STATE_WAITING;
    q_push(list, me);
    resched(me, 0);
    return me->wake;
}

/* makes the first thread of a wait list runnable; 1 when there was one */
static int wake_one(OSThread **list)
{
    OSThread *t = q_pop(list);
    if (!t) return 0;
    t->queue = NULL;
    if (t->state == OS_STATE_WAITING) { t->state = OS_STATE_RUNNABLE; t->seq = ++g_seq; }
    /* a stopped thread (stopped while parked) stays stopped: the message it was woken for is its to take when it runs again */
    return 1;
}

static void put_message(OSMesgQueue *mq, OSMesg msg, int jam)
{
    if (jam) {
        mq->first = (mq->first + mq->msgCount - 1) % mq->msgCount;
        mq->msg[mq->first] = msg;
    } else {
        mq->msg[(mq->first + mq->validCount) % mq->msgCount] = msg;
    }
    mq->validCount++;
}

static int32_t send_common(OSMesgQueue *mq, OSMesg msg, int32_t flag, int jam)
{
    int32_t rc = 0;
    kernel_lock();
    ensure_init();
    for (;;) {
        if (mq->validCount < mq->msgCount) {
            put_message(mq, msg, jam);
            if (wake_one(&mq->mtqueue)) preempt_check();
            break;
        }
        if (flag == OS_MESG_BLOCK && other_runnable(g_cur)) {
            if (park(mq, &mq->fullqueue) < 0) {
                rc = -1;
                break;
            }
            continue;
        }
        if (flag == OS_MESG_BLOCK) warn_block("send");
        rc = -1;
        break;
    }
    kernel_unlock();
    return rc;
}

int32_t osSendMesg(OSMesgQueue *mq, OSMesg msg, int32_t flag) { int32_t rc = send_common(mq, msg, flag, 0); SWITCH_POINT(SWITCH_SEND_MESG); return rc; }
int32_t osJamMesg(OSMesgQueue *mq, OSMesg msg, int32_t flag) { int32_t rc = send_common(mq, msg, flag, 1); SWITCH_POINT(SWITCH_JAM_MESG); return rc; }

/* A thread that blocks with no other thread to run (a host with one thread: the differential harness) waits for the completion of the transfer it started:
 * the RSP, RDP or SI interrupt that the idle thread's hardware step (hw_tick) delivers first. 1 when one was delivered. g_mu held. */
static int device_completion_locked(void);

int32_t osRecvMesg(OSMesgQueue *mq, OSMesg *msg, int32_t flag)
{
    int32_t rc = 0;
    int waits = flag == OS_MESG_BLOCK && mq->validCount == 0;
    if (waits) { switch_queue = mq; SWITCH_POINT(SWITCH_RECV_MESG); switch_queue = NULL; }
    kernel_lock();
    ensure_init();
    for (;;) {
        if (mq->validCount != 0) {
            if (msg) *msg = mq->msg[mq->first];
            mq->first = (mq->first + 1) % mq->msgCount;
            mq->validCount--;
            if (wake_one(&mq->fullqueue)) preempt_check();
            break;
        }
        if (flag == OS_MESG_BLOCK && other_runnable(g_cur)) {
            if (park(mq, &mq->mtqueue) < 0) {
                rc = -1;
                break;
            }
            continue;
        }
        if (flag == OS_MESG_BLOCK && device_completion_locked())
            continue;
        if (flag == OS_MESG_BLOCK) warn_block("recv");
        rc = -1;
        break;
    }
    kernel_unlock();
    if (!waits) SWITCH_POINT(SWITCH_RECV_MESG);
    return rc;
}

/* ======================================================================== events, VI retrace, clock */
static struct { OSMesgQueue *mq; OSMesg msg; } s_events[OS_NUM_EVENTS];
extern uint32_t gEventTypeFlag;     /* native_layout.c: the original's 0x8002C350, set once the pre-NMI event has a queue */
extern uint32_t __osShutdown;       /* native_layout.c: a reset is under way (the NMI handler's flag; never set natively) */

void osSetEventMesg(OSEvent e, OSMesgQueue *mq, OSMesg m)
{
    if (e >= OS_NUM_EVENTS) { fprintf(stderr, "platform: osSetEventMesg: bad event %u\n", e); abort(); }
    s_events[e].mq = mq;
    s_events[e].msg = m;
    if (e == OS_EVENT_PRENMI) {                     /* libultra: a reset already under way posts the message at once; the flag records that the pre-NMI event has a queue */
        if (__osShutdown && !gEventTypeFlag) osSendMesg(mq, m, OS_MESG_NOBLOCK);
        gEventTypeFlag = 1;
    }
}

/* the exception handler's send_mesg: the event's queue gets the event's message when it has room, and a thread waiting for it
 * becomes runnable. No thread switch: the caller of the hardware time (hw_tick) decides when the processor changes hands. g_mu
 * held. */
static void post_event_locked(OSEvent e)
{
    OSMesgQueue *mq = s_events[e].mq;
    if (!mq || mq->validCount >= mq->msgCount) return;
    put_message(mq, s_events[e].msg, 0);
    wake_one(&mq->mtqueue);
}

void kernel_post_event(OSEvent e)
{
    if (e >= OS_NUM_EVENTS) { fprintf(stderr, "platform: kernel_post_event: bad event %u\n", e); abort(); }
    kernel_lock();
    ensure_init();
    post_event_locked(e);
    kernel_unlock();
}

void kernel_preempt(void)
{
    kernel_lock();
    ensure_init();
    preempt_check();
    kernel_unlock();
}

/* ---- the clock: COUNT is a 64-bit value here, the VI field counter drives it */
static uint64_t s_count;                    /* COUNT, 46.875 MHz */
static uint64_t s_count_origin;             /* COUNT at the start of field 0 */
static uint32_t s_field;                    /* VI retraces since power-on */

#define FIELD_COUNTS (COUNT_HZ / VI_HZ)

void clock_set_origin(uint64_t origin)
{
    s_count_origin = origin;
    s_count = origin + (uint64_t)s_field * FIELD_COUNTS;
}

uint32_t video_count(void) { return s_field; }
uint32_t osGetCount(void) { return (uint32_t)s_count; }
OSTime osGetTime(void) { return s_count; }

/* the VI context's retrace message (osViSetEvent): sent every retraceCount fields by the platform's own retrace (video_retrace)
 * when no video manager is installed; the manager (hw.c) reads it through video_event instead. */
static OSMesgQueue *s_vi_mq;
static OSMesg s_vi_msg;
static uint32_t s_vi_every = 1, s_vi_phase;

void (*video_set_event_hook)(OSMesgQueue *mq, OSMesg m, uint32_t retraceCount);

void osViSetEvent(OSMesgQueue *mq, OSMesg m, uint32_t retraceCount)
{
    if (video_set_event_hook) {
        video_set_event_hook(mq, m, retraceCount);
        return;
    }
    s_vi_mq = mq;
    s_vi_msg = m;
    s_vi_every = retraceCount ? retraceCount : 1;
    s_vi_phase = 0;
}

void video_event(OSMesgQueue **mq, OSMesg *msg, uint32_t *retrace_count)
{
    *mq = s_vi_mq;
    *msg = s_vi_msg;
    *retrace_count = s_vi_every;
}

void video_retrace(void)
{
    s_field++;
    s_count = s_count_origin + (uint64_t)s_field * FIELD_COUNTS;
    kernel_post_event(OS_EVENT_VI);
    if (s_vi_mq && ++s_vi_phase >= s_vi_every) {
        s_vi_phase = 0;
        kernel_lock();
        if (s_vi_mq->validCount < s_vi_mq->msgCount) {
            put_message(s_vi_mq, s_vi_msg, 0);
            wake_one(&s_vi_mq->mtqueue);
        }
        kernel_unlock();
    }
}

/* ---- the audio interface: AI_DACRATE / AI_BITRATE and the buffer FIFO */
int32_t video_clock = 48681812;
uint32_t audio_if_dacrate, audio_if_bitrate;

/* The AI's two-entry DMA FIFO. A queued buffer plays len / 4 stereo frames at osViClock / (AI_DACRATE + 1) frames per second; when
 * the playing buffer ends the next queued one starts and the AI interrupt is raised (OS_EVENT_AI). The FIFO full flag is what
 * __osAiDeviceBusy reads: osAiSetNextBuffer returns -1 then and writes nothing. */
static uint32_t s_ai_len[2];
static int s_ai_n;                          /* buffers in the FIFO (0 idle, 2 full) */
static uint64_t s_ai_end;                   /* COUNT at which the playing buffer ends */
static uint8_t s_ai_needs_align;            /* hdwrBugFlag: the previous buffer ended on an 8 KB boundary */
static HwHost s_host;
uint64_t (*audio_if_len_hook)(uint32_t len, uint64_t now, uint64_t dflt);

void hw_host_set(const HwHost *h)
{
    if (h) s_host = *h; else memset(&s_host, 0, sizeof s_host);
}

static uint64_t ai_count_len(uint32_t len)
{
    uint64_t clock = (uint32_t)video_clock;
    uint64_t d = !clock || !audio_if_dacrate ? FIELD_COUNTS      /* no rate programmed yet: one field */
               : len / 4u * (uint64_t)COUNT_HZ * ((uint64_t)audio_if_dacrate + 1u) / clock;
    return audio_if_len_hook ? audio_if_len_hook(len, s_count, d) : d;
}

/* osAiSetNextBuffer(buf, size): the DMA address register gets buf - 0x2000 when the hdwrBugFlag is set (the hardware adds the 0x2000
 * back, so the samples start at buf: the host gets buf), then the flag becomes ((buf + size) & 0x1FFF) == 0. A full FIFO answers -1. */
int32_t osAiSetNextBuffer(void *buf, uint32_t size)
{
    if (s_ai_n == 2) return -1;
    s_ai_needs_align = ((((uintptr_t)buf + size) & 0x1FFFu) == 0) ? 1 : 0;
    s_ai_len[s_ai_n++] = size;
    if (s_ai_n == 1) s_ai_end = s_count + ai_count_len(size);
    if (s_host.audio) s_host.audio(s_host.user, buf, size);
    return 0;
}

int32_t audio_if_device_busy(void) { return s_ai_n == 2; }
int32_t audio_if_needs_align(void) { return s_ai_needs_align; }

/* ---- the hardware step */
static int s_sp_pending, s_dp_pending, s_si_pending, s_stop;
static uint32_t s_sp_type;
static uint32_t s_compare;                  /* COP0 Compare (__osSetCompare) */
static int s_compare_armed;
static uint32_t s_ai_events;

void hw_sp_started(uint32_t task_type) { s_sp_type = task_type; s_sp_pending = 1; }
void hw_si_started(void) { s_si_pending = 1; }

static int device_completion_locked(void)
{
    if (s_sp_pending) {
        s_sp_pending = 0;
        if (s_sp_type == 1) s_dp_pending = 1;
        post_event_locked(OS_EVENT_SP);
    } else if (s_dp_pending) {
        s_dp_pending = 0;
        post_event_locked(OS_EVENT_DP);
    } else if (s_si_pending) {
        s_si_pending = 0;
        post_event_locked(OS_EVENT_SI);
    } else {
        return 0;
    }
    return 1;
}
void hw_set_compare(uint32_t value) { s_compare = value; s_compare_armed = 1; }
uint32_t hw_ai_events(void) { return s_ai_events; }

static void post_event_quiet(OSEvent e)
{
    kernel_lock();
    post_event_locked(e);
    kernel_unlock();
}

/* the VI retrace: the field counter and COUNT, the VI event, then the host's retrace hook (nonzero stops the machine) */
static void hw_retrace(void)
{
    s_field++;
    s_count = s_count_origin + (uint64_t)s_field * FIELD_COUNTS;
    post_event_quiet(OS_EVENT_VI);
    if (s_host.retrace && s_host.retrace(s_host.user, s_field)) s_stop = 1;
}

static uint64_t next_retrace_count(void) { return s_count_origin + (uint64_t)(s_field + 1) * FIELD_COUNTS; }

/* parks the calling thread, which keeps the processor for good, and wakes the host thread waiting in kernel_run */
void kernel_halt(void)
{
    kernel_lock();
    g_halted = 1;
#if PLATFORM_FIBERS
    fiber_switch(&host_of(g_cur)->fiber, &g_main_host.fiber);   /* back to the host in kernel_run / kernel_host_resume, for good */
    fprintf(stderr, "platform: a halted machine was resumed\n");
    abort();
#else
    pthread_cond_broadcast(&g_done_cv);
    for (;;) pthread_cond_wait(&host_of(g_cur)->cv, &g_mu);
#endif
}

#if PLATFORM_FIBERS
void kernel_host_yield(void)
{
    OSThread *me = g_cur;
    g_host_yielder = me;
    fiber_switch(&host_of(me)->fiber, &g_main_host.fiber);
}

int kernel_host_resume(void)
{
    OSThread *t = g_host_yielder;
    if (g_halted) return 1;
    if (!t) return -1;
    g_host_yielder = NULL;
    fiber_switch(&g_main_host.fiber, &host_of(t)->fiber);
    return g_halted ? 1 : 0;
}

int kernel_host_waiting(void) { return g_host_yielder != NULL; }

int kernel_fiber_stacks(KernelStackRange *out, int max)
{
    int n = 0;
    for (int i = 0; i < g_host_pool_used; i++) {
        HostT *h = &g_host_pool[i];
        if (!h->stack) continue;
        if (n < max) {
            const unsigned char *high = h->stack + FIBER_STACK_BYTES, *low = high;
            if (h->launched) {
                low = (const unsigned char *)fiber_stack_low(&h->fiber);
                if (!low || low < h->stack || low > high) low = h->stack;   /* unknown: all of it */
            }
            out[n].base = h->stack;
            out[n].low = low;
            out[n].high = high;
        }
        n++;
    }
    return n;
}
void kernel_host_region(const void **p, size_t *n) { *p = &g_main_host; *n = sizeof g_main_host; }
/* the thread whose fiber stack holds p ("T<id>(pri <priority>)"), the stack's base and its bytes; NULL: none (a host's debugging query) */
const char *kernel_fiber_stack_owner(const void *p, const void **base, size_t *bytes)
{
    const unsigned char *a = p;
    for (int i = 0; i < g_nall; i++) {
        OSThread *t = g_all[i];
        HostT *h = t->host;
        if (!h || !h->stack || a < h->stack || a >= h->stack + FIBER_STACK_BYTES) continue;
        *base = h->stack;
        *bytes = FIBER_STACK_BYTES;
        return kernel_thread_name(t);
    }
    return NULL;
}
#else
void kernel_host_region(const void **p, size_t *n) { *p = NULL; *n = 0; }
const char *kernel_fiber_stack_owner(const void *p, const void **base, size_t *bytes) { (void)p; (void)base; (void)bytes; return NULL; }
void kernel_host_yield(void) {}
int kernel_host_resume(void) { return -1; }
int kernel_host_waiting(void) { return 0; }
int kernel_fiber_stacks(KernelStackRange *out, int max) { (void)out; (void)max; return 0; }
#endif
int kernel_halted(void) { return g_halted; }

/* Delivers the next hardware event; called with the processor by the idle thread or a spinning thread. Afterwards a woken
 * higher-priority thread runs. */
void hw_tick(void)
{
    if (s_sp_pending) {
        s_sp_pending = 0;
        if (s_sp_type == 1) s_dp_pending = 1;
        post_event_quiet(OS_EVENT_SP);
    } else if (s_dp_pending) {
        s_dp_pending = 0;
        post_event_quiet(OS_EVENT_DP);
    } else if (s_si_pending) {
        s_si_pending = 0;
        post_event_quiet(OS_EVENT_SI);
    } else {
        /* the next of: the end of the AI buffer, COUNT reaches COMPARE (timer interrupt), the VI retrace */
        uint64_t next_vi = next_retrace_count();
        uint32_t to_cmp = s_compare - (uint32_t)s_count;
        if (s_ai_n && s_ai_end <= next_vi && (!s_compare_armed || to_cmp == 0 || s_ai_end <= s_count + to_cmp)) {
            if (s_ai_end > s_count) s_count = s_ai_end;
            s_ai_len[0] = s_ai_len[1];
            s_ai_n--;
            s_ai_end = s_ai_n ? s_count + ai_count_len(s_ai_len[0]) : 0;
            s_ai_events++;
            post_event_quiet(OS_EVENT_AI);
        } else if (s_compare_armed && to_cmp != 0 && s_count + to_cmp <= next_vi) {
            s_count += to_cmp;
            s_compare_armed = 0;
            post_event_quiet(OS_EVENT_COUNTER);
        } else {
            hw_retrace();
        }
    }
    if (s_stop) kernel_halt();
    kernel_preempt();
}

/* the next hardware event, unless it is the VI retrace (0 then, nothing done): RSP / RDP / SI completions, an AI buffer end or the
 * timer inside the current field */
int hw_tick_in_field(void)
{
    if (!s_sp_pending && !s_dp_pending && !s_si_pending) {
        uint64_t next_vi = next_retrace_count();
        uint32_t to_cmp = s_compare - (uint32_t)s_count;
        int ai = s_ai_n && s_ai_end <= next_vi;
        int cmp = s_compare_armed && to_cmp != 0 && s_count + to_cmp <= next_vi;
        if (!ai && !cmp) return 0;
    }
    hw_tick();
    return 1;
}

void hw_idle(void)
{
    for (;;) hw_tick();
}

/* ======================================================================== running the machine */
/* The host program's thread waits until the machine halts (the retrace hook asked for it): it leaves the scheduling and the best
 * runnable thread gets the processor. */
int kernel_run(void)
{
    kernel_lock();
    ensure_init();
    g_main.state = OS_STATE_STOPPED;
    OSThread *n = pick();
    if (!n) { g_main.state = OS_STATE_RUNNING; kernel_unlock(); return -1; }
    dispatch(n);
#if PLATFORM_FIBERS
    char mark;
    g_main_host.stack_mark = &mark;   /* host state: in the host record, which snapshots leave out */
    hand_over(&g_main, n);              /* back here at kernel_halt or at the first kernel_host_yield */
#else
    while (!g_halted) pthread_cond_wait(&g_done_cv, &g_mu);
#endif
    kernel_unlock();
    return 0;
}

int kernel_thread_count(void)
{
    int n = 0;
    kernel_lock();
    for (int i = 0; i < g_nall; i++) if (g_all[i]->slot >= 0) n++;
    kernel_unlock();
    return n;
}

/* NEW (the online version): the order of becoming runnable renumbered 1, 2, ... among the threads of each priority (g_seq the largest). The
 * seq values are only ever compared between threads of the same priority (pick, preempt_check, deadlock_break: FIFO among equals), so nothing
 * the threads do changes. What goes away is the count of switches so far and the order between threads of different priorities, both of
 * which differ between peers when view-side work (the sound driver's sample reads on the audio and DMA threads) wakes threads a different
 * number of times. */
void kernel_seq_compact(void)
{
    OSThread *order[MAX_THREADS];
    int n = 0;
    uint64_t last = 0;
    kernel_lock();
    for (int i = 0; i < g_nall; i++) {   /* by priority, then seq */
        OSThread *t = g_all[i];
        int k = n++;
        while (k > 0 && (order[k - 1]->priority > t->priority || (order[k - 1]->priority == t->priority && order[k - 1]->seq > t->seq))) {
            order[k] = order[k - 1];
            k--;
        }
        order[k] = t;
    }
    for (int i = 0, rank = 0; i < n; i++) {
        rank = i > 0 && order[i - 1]->priority == order[i]->priority ? rank + 1 : 1;
        order[i]->seq = (uint64_t)rank;
        if ((uint64_t)rank > last) last = (uint64_t)rank;
    }
    g_seq = last;
    kernel_unlock();
}

void kernel_dump(FILE *f)
{
    static const char *sn[] = { "?", "stopped", "runnable", "?", "running", "?", "?", "?", "waiting" };
    kernel_lock();
    for (int i = 0; i < g_nall; i++) {
        OSThread *t = g_all[i];
        if (t->slot < 0) continue;
        fprintf(f, "THREAD T%d(pri %d) state=%s", t->id, t->priority, t->state <= 8 ? sn[t->state] : "?");
        if (t->state == OS_STATE_WAITING && t->queue)
            fprintf(f, " on queue %p (%s)", (void *)t->queue, q_has(t->queue->fullqueue, t) ? "send, full" : "recv, empty");
        fprintf(f, "\n");
    }
    kernel_unlock();
}

const char *kernel_thread_name(const OSThread *t)
{
    static char b[8][32];
    static int k;
    char *s = b[k++ & 7];
    if (!t) return "boot";
    snprintf(s, 32, "T%d(pri %d)", t->id, t->priority);
    return s;
}

/* ======================================================================== read-only views (kernel_view.h) */
int kernel_threads(OSThread **out, int max)
{
    int n = 0;
    kernel_lock();
    for (int32_t slot = 0; slot < g_slots; slot++)
        for (int i = 0; i < g_nall; i++)
            if (g_all[i]->slot == slot && n < max) out[n++] = g_all[i];
    kernel_unlock();
    return n;
}

void kernel_event(OSEvent e, OSMesgQueue **mq, OSMesg *msg)
{
    *mq = e < OS_NUM_EVENTS ? s_events[e].mq : NULL;
    *msg = e < OS_NUM_EVENTS ? s_events[e].msg : NULL;
}

int kernel_queues(OSMesgQueue **out, int max)
{
    int n = g_nqueues < max ? g_nqueues : max;
    for (int i = 0; i < n; i++) out[i] = g_queues[i];
    return n;
}

OSThread *kernel_running(void)
{
    return g_cur;
}

/* the host stack of every thread that has run (and the host program's own): [base - size, base) */
#ifdef _WIN32
/* Windows has no pthread_get_stackaddr_np: a thread reads its own stack bounds (kernel32 GetCurrentThreadStackLimits), and thread_main
 * records them in the thread's HostT */
__declspec(dllimport) void __stdcall GetCurrentThreadStackLimits(unsigned long long *low, unsigned long long *high);
static void stack_record(HostT *h)
{
    GetCurrentThreadStackLimits(&h->stack_lo, &h->stack_hi);
}
static int on_host_stack(const HostT *h, const void *p)
{
    return (uintptr_t)p >= h->stack_lo && (uintptr_t)p < h->stack_hi;
}
static int on_own_stack(const void *p)
{
    unsigned long long lo, hi;
    GetCurrentThreadStackLimits(&lo, &hi);
    return (uintptr_t)p >= lo && (uintptr_t)p < hi;
}
#elif PLATFORM_FIBERS
static int on_host_stack(const HostT *h, const void *p)
{
    return h->stack && (const unsigned char *)p >= h->stack && (const unsigned char *)p < h->stack + FIBER_STACK_BYTES;
}
/* the host's own stack has no recorded bounds in fiber mode: the 8 MB below the mark kernel_run took (a test-tool view, kernel_view.h) */
static int on_own_stack(const void *p)
{
    if (g_cur && g_cur != &g_main && g_cur->host && on_host_stack((const HostT *)g_cur->host, p)) return 1;
    const char *mark = g_main_host.stack_mark;
    return mark && (const char *)p <= mark + 4096 && (const char *)p > mark - (8 << 20);
}
#else
static int on_thread_stack(pthread_t th, const void *p)
{
    const char *top = (const char *)pthread_get_stackaddr_np(th);
    size_t size = pthread_get_stacksize_np(th);
    return (const char *)p < top && (const char *)p >= top - size;
}
static int on_host_stack(const HostT *h, const void *p)
{
    return on_thread_stack(h->th, p);
}
static int on_own_stack(const void *p)
{
    return on_thread_stack(pthread_self(), p);
}
#endif

int kernel_on_stack(const void *p)
{
    int hit = 0;
    kernel_lock();
    for (int i = 0; i < g_nall && !hit; i++) {
        HostT *h = (HostT *)g_all[i]->host;
        if (g_all[i] == &g_main) continue;
        if (h && h->launched && on_host_stack(h, p)) hit = 1;
    }
    kernel_unlock();
    return hit || on_own_stack(p);
}

void kernel_records_only(int on)
{
    kernel_lock();
    ensure_init();
    g_records_only = on;
    kernel_unlock();
}

void kernel_running_id(int32_t id)
{
    kernel_lock();
    ensure_init();
    if (g_records_only) g_main.id = id;
    kernel_unlock();
}

/* a thread record waits on mq (records-only mode): what a thread parked in osRecvMesg on mq looks like */
/* A reset of the console (the entry's .bss clear, boot/boot_spine.c bsp_entry): a thread record or a queue that lies in the cleared range goes back to its
 * zero state, and the kernel forgets it (boot then makes it again). A thread is taken off the queue it waited on first. The running thread is never one
 * (the entry runs before any thread of the game). */
void kernel_thread_zero(OSThread *t)
{
    kernel_lock();
    if (t->queue) { q_remove(&t->queue->mtqueue, t); q_remove(&t->queue->fullqueue, t); }
    unreg(t);
    kernel_unlock();
    memset(t, 0, sizeof *t);
}
void service_queue_zero(struct OSMesgQueue *mq)
{
    kernel_lock();
    for (int i = 0; i < g_nqueues; i++)
        if (g_queues[i] == mq) { memmove(&g_queues[i], &g_queues[i + 1], (size_t)(g_nqueues - i - 1) * sizeof g_queues[0]); g_nqueues--; break; }
    for (OSThread *t = mq->mtqueue; t; t = t->next) t->queue = NULL;
    for (OSThread *t = mq->fullqueue; t; t = t->next) t->queue = NULL;
    kernel_unlock();
    memset(mq, 0, sizeof *mq);
}

void kernel_park_record(OSThread *t, OSMesgQueue *mq)
{
    kernel_lock();
    ensure_init();
    reg(t);
    if (t->queue) { q_remove(&t->queue->mtqueue, t); q_remove(&t->queue->fullqueue, t); }
    t->state = OS_STATE_WAITING;
    t->queue = mq;
    q_push(&mq->mtqueue, t);
    kernel_unlock();
}
