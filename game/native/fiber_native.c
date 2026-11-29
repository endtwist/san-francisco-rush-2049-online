/*
 * fiber_native.c -- the native backend of fiber.h: arm64 (Darwin and Linux) and x86-64 System V.
 *
 * A suspended fiber's context is a frame on its own stack: the callee-saved registers, the return address and the FP control word
 * (arm64 FPCR, x86-64 MXCSR and the x87 control word). The FP control word is part of the context because the game's threads set
 * flush-to-zero per thread (fpu_set_fcsr), and in fiber mode they share one host thread. The Fiber record holds only the stack
 * pointer, so a snapshot of the fiber's stack from that pointer up to its top captures the whole context.
 *
 * fiber_swap_context(save, load): pushes the frame, stores sp into *save, loads sp = load, pops the frame there and returns into it.
 * A new fiber gets a frame whose return address is fiber_start, with the entry and its argument in callee-saved registers.
 */
#include "native/fiber.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct NativeFiber { void *sp; } NativeFiber;
_Static_assert(sizeof(NativeFiber) <= FIBER_RECORD_SIZE, "Fiber record too small for the native backend");

void fiber_swap_context(void **save_sp, void *load_sp);
void fiber_start(void);

#if defined(__APPLE__)
#define FIBER_SYM(name) "_" #name
#else
#define FIBER_SYM(name) #name
#endif

#if defined(__aarch64__)
/* frame (176 bytes, from sp up): x19..x28, x29 (fp), x30 (return address), d8..d15, fpcr, padding */
enum { FRAME_BYTES = 176, FRAME_X19 = 0, FRAME_X20 = 1, FRAME_X30 = 11, FRAME_FPCR = 20 };
__asm__(
    ".text\n"
    ".p2align 2\n"
    ".globl " FIBER_SYM(fiber_swap_context) "\n"
    FIBER_SYM(fiber_swap_context) ":\n"
    "    sub  sp, sp, #176\n"
    "    stp  x19, x20, [sp, #0]\n"
    "    stp  x21, x22, [sp, #16]\n"
    "    stp  x23, x24, [sp, #32]\n"
    "    stp  x25, x26, [sp, #48]\n"
    "    stp  x27, x28, [sp, #64]\n"
    "    stp  x29, x30, [sp, #80]\n"
    "    stp  d8, d9, [sp, #96]\n"
    "    stp  d10, d11, [sp, #112]\n"
    "    stp  d12, d13, [sp, #128]\n"
    "    stp  d14, d15, [sp, #144]\n"
    "    mrs  x9, fpcr\n"
    "    str  x9, [sp, #160]\n"
    "    mov  x9, sp\n"
    "    str  x9, [x0]\n"
    "    mov  sp, x1\n"
    "    ldr  x9, [sp, #160]\n"
    "    msr  fpcr, x9\n"
    "    ldp  x19, x20, [sp, #0]\n"
    "    ldp  x21, x22, [sp, #16]\n"
    "    ldp  x23, x24, [sp, #32]\n"
    "    ldp  x25, x26, [sp, #48]\n"
    "    ldp  x27, x28, [sp, #64]\n"
    "    ldp  x29, x30, [sp, #80]\n"
    "    ldp  d8, d9, [sp, #96]\n"
    "    ldp  d10, d11, [sp, #112]\n"
    "    ldp  d12, d13, [sp, #128]\n"
    "    ldp  d14, d15, [sp, #144]\n"
    "    add  sp, sp, #176\n"
    "    ret\n"
    ".globl " FIBER_SYM(fiber_start) "\n"
    FIBER_SYM(fiber_start) ":\n"
    "    mov  x0, x20\n"
    "    blr  x19\n"
    "    brk  #0\n");                              /* an entry returned: fiber.h forbids it */
#define FIBER_RED_ZONE 0
static uint64_t current_fp_control(void)
{
    uint64_t fpcr;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    return fpcr;
}
#elif defined(__x86_64__) && !defined(_WIN32)
/* frame (64 bytes, from sp up): mxcsr (4) and x87 control word (2), r15, r14, r13, r12, rbx, rbp, return address */
enum { FRAME_BYTES = 64, FRAME_FP = 0, FRAME_R13 = 3, FRAME_R12 = 4, FRAME_RET = 7 };
__asm__(
    ".text\n"
    ".p2align 4\n"
    ".globl " FIBER_SYM(fiber_swap_context) "\n"
    FIBER_SYM(fiber_swap_context) ":\n"
    "    pushq %rbp\n"
    "    pushq %rbx\n"
    "    pushq %r12\n"
    "    pushq %r13\n"
    "    pushq %r14\n"
    "    pushq %r15\n"
    "    subq  $8, %rsp\n"
    "    stmxcsr (%rsp)\n"
    "    fnstcw 4(%rsp)\n"
    "    movq  %rsp, (%rdi)\n"
    "    movq  %rsi, %rsp\n"
    "    ldmxcsr (%rsp)\n"
    "    fldcw 4(%rsp)\n"
    "    addq  $8, %rsp\n"
    "    popq  %r15\n"
    "    popq  %r14\n"
    "    popq  %r13\n"
    "    popq  %r12\n"
    "    popq  %rbx\n"
    "    popq  %rbp\n"
    "    ret\n"
    ".globl " FIBER_SYM(fiber_start) "\n"
    FIBER_SYM(fiber_start) ":\n"
    "    movq  %r13, %rdi\n"
    "    callq *%r12\n"
    "    ud2\n");                                  /* an entry returned: fiber.h forbids it */
#define FIBER_RED_ZONE 128
static uint64_t current_fp_control(void)
{
    uint32_t mxcsr;
    uint16_t x87;
    __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
    __asm__ volatile("fnstcw %0" : "=m"(x87));
    return (uint64_t)mxcsr | (uint64_t)x87 << 32;
}
#else
#error "fiber_native.c: no context switch for this host (arm64 and x86-64 System V only)"
#endif

void fiber_main_init(Fiber *f, void *buffer, size_t size)
{
    (void)buffer; (void)size;
    memset(f, 0, sizeof *f);
}

void fiber_create(Fiber *f, void *stack, size_t size, void (*entry)(void *), void *arg)
{
    NativeFiber *nf = (NativeFiber *)f->record;
    uintptr_t top = ((uintptr_t)stack + size) & ~(uintptr_t)15;
    uint64_t *frame;
    memset(f, 0, sizeof *f);
#if defined(__aarch64__)
    frame = (uint64_t *)(top - FRAME_BYTES);           /* sp after the pop: top (16-aligned), the AAPCS64 entry condition */
    memset(frame, 0, FRAME_BYTES);
    frame[FRAME_X19] = (uint64_t)(uintptr_t)entry;
    frame[FRAME_X20] = (uint64_t)(uintptr_t)arg;
    frame[FRAME_X30] = (uint64_t)(uintptr_t)fiber_start;
    frame[FRAME_FPCR] = current_fp_control();
#else
    /* the return address sits at top - 24, so fiber_start runs with rsp = top - 16 (16-aligned) and its call meets the ABI */
    frame = (uint64_t *)(top - 24 - 7 * 8);
    memset(frame, 0, FRAME_BYTES);
    frame[FRAME_FP] = current_fp_control();
    frame[FRAME_R12] = (uint64_t)(uintptr_t)entry;
    frame[FRAME_R13] = (uint64_t)(uintptr_t)arg;
    frame[FRAME_RET] = (uint64_t)(uintptr_t)fiber_start;
#endif
    /* the ABI's stack alignment (code compiled for it addresses its frame with that assumption):
     * arm64: sp % 16 == 0 everywhere, so the frame (176 bytes) leaves sp = top, 16-aligned, when fiber_start runs;
     * x86-64: rsp % 16 == 8 at a function's entry (after the call's push): fiber_start runs at rsp = top - 16 and its call enters
     * the entry at top - 24 */
    assert(top % 16 == 0);
    assert(top - (uintptr_t)stack <= size && top > (uintptr_t)stack + FRAME_BYTES + 64);
#if defined(__aarch64__)
    assert(((uintptr_t)frame + FRAME_BYTES) % 16 == 0);
#else
    assert(((uintptr_t)&frame[FRAME_RET] + 8) % 16 == 0);
#endif
    nf->sp = frame;
}

void fiber_switch(Fiber *from, Fiber *to)
{
    NativeFiber *nf = (NativeFiber *)from->record, *nt = (NativeFiber *)to->record;
    fiber_swap_context(&nf->sp, nt->sp);
}

void *fiber_stack_low(const Fiber *f)
{
    const NativeFiber *nf = (const NativeFiber *)f->record;
    return nf->sp ? (char *)nf->sp - FIBER_RED_ZONE : NULL;
}
