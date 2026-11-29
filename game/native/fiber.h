/*
 * fiber.h -- the context switch of the kernel's fiber mode (platform.c built with PLATFORM_FIBERS=1).
 *
 * In fiber mode every game thread is a fiber on the one host thread that runs the machine, not a host thread of its own. The
 * scheduler (platform.c) is unchanged: it already lets exactly one game thread run at a time, so a hand-off becomes a fiber
 * switch where the threaded build signals a condition variable. Every byte a suspended game thread owns (its stack, its saved
 * registers) then lies in memory the program allocated, which is what lets the rollback snapshot (game/native/snapshot.h) save and
 * restore the whole machine between two fields.
 *
 * Two backends implement these three calls:
 *   fiber_native.c      arm64 and x86-64 (System V): the callee-saved registers and the FP control word are pushed on the
 *                       suspended fiber's own stack; the Fiber record holds only its stack pointer.
 *   fiber_emscripten.c  emscripten_fiber_swap (Asyncify); the Asyncify buffer is taken from the bottom of the stack handed to
 *                       fiber_create, so a game-thread stack is at least FIBER_STACK_MIN bytes.
 *
 * Rules for the callers:
 *   - an entry function never returns (undefined on Emscripten): it ends in a fiber_switch away that never comes back;
 *   - a Fiber record and its stack are owned by the caller and must stay put while the fiber exists;
 *   - fiber_switch saves the running context into `from` and resumes `to`; it returns when something switches back to `from`.
 */
#ifndef NATIVE_FIBER_H
#define NATIVE_FIBER_H

#include <stddef.h>

#define FIBER_RECORD_SIZE 64                /* the bytes of a Fiber record, enough for either backend */
#define FIBER_STACK_MIN (512u * 1024u)      /* the smallest game-thread stack (the Emscripten backend takes its Asyncify buffer from it) */

typedef struct Fiber {
    _Alignas(16) unsigned char record[FIBER_RECORD_SIZE];   /* backend-private */
} Fiber;

/* Makes `f` the record of the running context (the host's own stack). `buffer` / `size`: the Asyncify buffer of that context on
 * Emscripten (a static of the host); the native backend ignores them. */
void fiber_main_init(Fiber *f, void *buffer, size_t size);

/* Prepares `f` to run entry(arg) on [stack, stack + size) the first time something switches to it. */
void fiber_create(Fiber *f, void *stack, size_t size, void (*entry)(void *), void *arg);

/* Suspends the running context into `from` and resumes `to`. */
void fiber_switch(Fiber *from, Fiber *to);

/* The lowest address the suspended fiber `f` still uses on its stack (its saved stack pointer less the red zone): a snapshot of
 * a suspended fiber needs [fiber_stack_low(f), stack top). NULL when the backend cannot tell (Emscripten: the snapshot there is the
 * whole linear memory). */
void *fiber_stack_low(const Fiber *f);

#endif
