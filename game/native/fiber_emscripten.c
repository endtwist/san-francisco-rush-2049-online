/*
 * fiber_emscripten.c -- the Emscripten backend of fiber.h: emscripten_fiber_swap on Asyncify.
 *
 * A switch unwinds the running context's Wasm call stack into its Asyncify buffer and rewinds the target's from its own. Both the C
 * stacks (the shadow stack Emscripten keeps in linear memory) and the Asyncify buffers lie in linear memory, so a suspended machine
 * is entirely in the Wasm memory: a copy of it is a snapshot (fiber_stack_low answers NULL for that reason).
 *
 * fiber_create splits the stack it is handed, cut to 16-byte bounds: the lower half is the fiber's Asyncify buffer, the upper half its
 * C stack. fiber_main_init without a buffer takes one from a small static pool (the host's own context and, in a host that adopts
 * another context, that one).
 *
 * Asyncify: the module must be linked with -sASYNCIFY (web/build.sh). A switch is synchronous: emscripten's fiber trampoline runs the
 * target at once, and control comes back to the caller of the export that started the chain once that chain switches back to the
 * host. An export whose call switches fibers returns garbage to JavaScript (the unwound call's value): such exports return void.
 */
#include "native/fiber.h"

#include <emscripten/fiber.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

_Static_assert(sizeof(emscripten_fiber_t) <= FIBER_RECORD_SIZE, "emscripten_fiber_t does not fit a Fiber record");

#define FIBER_ASYNCIFY_DIVISOR 2u                 /* the Asyncify buffer is 1/2 of a fiber's stack */
#define MAIN_CONTEXT_BUFFER_BYTES (256u * 1024u)  /* the Asyncify buffer of an adopted context */
#define MAIN_CONTEXT_SLOTS 4
#define STACK_ALIGN 16u                            /* the shadow stack pointer's alignment (the wasm ABI) */

static emscripten_fiber_t *record_of(Fiber *f) { return (emscripten_fiber_t *)(void *)f->record; }

static unsigned char main_context_buffers[MAIN_CONTEXT_SLOTS][MAIN_CONTEXT_BUFFER_BYTES] __attribute__((aligned(16)));
static Fiber *main_context_owner[MAIN_CONTEXT_SLOTS];

/* the static buffer of an adopted context: the slot that record already had, else a free one */
static void *main_context_buffer(Fiber *f)
{
    for (int i = 0; i < MAIN_CONTEXT_SLOTS; i++)
        if (main_context_owner[i] == f) return main_context_buffers[i];
    for (int i = 0; i < MAIN_CONTEXT_SLOTS; i++)
        if (!main_context_owner[i]) { main_context_owner[i] = f; return main_context_buffers[i]; }
    fprintf(stderr, "fiber_emscripten: more than %d adopted contexts\n", MAIN_CONTEXT_SLOTS);
    abort();
}

/* the static Asyncify buffers of adopted contexts: their bytes mean something only while that context is switched out, so a rollback
 * snapshot taken from the running host leaves them out (web/src/web_match.c) */
void fiber_emscripten_main_buffers(const void **p, size_t *n);
void fiber_emscripten_main_buffers(const void **p, size_t *n)
{
    *p = main_context_buffers;
    *n = sizeof main_context_buffers;
}

void fiber_main_init(Fiber *f, void *buffer, size_t size)
{
    if (!buffer) { buffer = main_context_buffer(f); size = MAIN_CONTEXT_BUFFER_BYTES; }
    emscripten_fiber_init_from_current_context(record_of(f), buffer, size);
}

/* every fiber record fiber_create prepared (the game's threads: a fixed set, their records never move) */
#define MAX_FIBERS 64
static Fiber *created[MAX_FIBERS];
static int ncreated;

static void remember(Fiber *f)
{
    for (int i = 0; i < ncreated; i++) if (created[i] == f) return;
    if (ncreated < MAX_FIBERS) created[ncreated++] = f;
}

/* The dead bytes of every suspended fiber: between the top of its Asyncify buffer's saved frames and its C stack pointer. What lies
 * there is left over from calls that have returned (a frame the view side made, say, on the first run of a field and not on a
 * re-simulation): a rollback snapshot and its hash leave it out (web/src/web_match.c). Returns the count of [lo, hi) pairs. */
int fiber_emscripten_dead_ranges(uintptr_t (*out)[2], int max);
int fiber_emscripten_dead_ranges(uintptr_t (*out)[2], int max)
{
    int n = 0;
    for (int i = 0; i < ncreated; i++) {
        const emscripten_fiber_t *r = record_of(created[i]);
        uintptr_t lo = (uintptr_t)r->asyncify_data.stack_ptr, hi = (uintptr_t)r->stack_ptr;
        if (lo >= hi) continue;
        if (n < max) { out[n][0] = lo; out[n][1] = hi; }
        n++;
    }
    return n;
}

void fiber_create(Fiber *f, void *stack, size_t size, void (*entry)(void *), void *arg)
{
    remember(f);
    if (size < FIBER_STACK_MIN) { fprintf(stderr, "fiber_emscripten: a stack of %zu bytes is below FIBER_STACK_MIN\n", size); abort(); }
    /* both halves start and end on 16 bytes: the compiler assumes the shadow stack pointer is 16-byte aligned (it addresses a
     * local array's element as (frame + offset) | 12, for one), and the stack pointer of a fiber starts at the end of its C stack.
     * An 8-aligned stack from malloc made those stores land 8 bytes off: a silent miscompile of correct C. */
    uintptr_t low = ((uintptr_t)stack + STACK_ALIGN - 1) & ~(uintptr_t)(STACK_ALIGN - 1);
    uintptr_t high = ((uintptr_t)stack + size) & ~(uintptr_t)(STACK_ALIGN - 1);
    size_t usable = (size_t)(high - low);
    size_t asyncify_bytes = (usable / FIBER_ASYNCIFY_DIVISOR) & ~(size_t)(STACK_ALIGN - 1);
    unsigned char *base = (unsigned char *)low;
    emscripten_fiber_init(record_of(f), entry, arg, base + asyncify_bytes, usable - asyncify_bytes, base, asyncify_bytes);
}

void fiber_switch(Fiber *from, Fiber *to)
{
    emscripten_fiber_swap(record_of(from), record_of(to));
}

void *fiber_stack_low(const Fiber *f)
{
    (void)f;
    return NULL;
}
