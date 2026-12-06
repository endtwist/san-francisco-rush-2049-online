/*
 * hw.h -- the devices of the machine the game runs on, as native platform code: the video interface and its manager thread, the
 * RSP / RDP task interface, the PI manager and its DMA, the interrupt and COMPARE registers and osInitialize.
 *
 * The kernel they run on (threads, message queues, events, the clock and the hardware time) is platform.h. Every object is typed:
 * a queue is an OSMesgQueue with its slot buffer, a thread an OSThread, a message a pointer, a mode an OSViMode of the model
 * (native/types.h), a task the scheduler's OSScTask, a DMA request an OSIoMesg. No device has an N64 address. The only addresses
 * left are the display addresses of the frame buffers (osViSwapBuffer, osViGetNextFramebuffer), which the model holds as words
 * (OSScTask.framebuffer, pending_fb) until the render lane makes the buffers objects.
 *
 * What the host provides (HwDevices): the presentation of a frame, the RSP task endpoint, the cartridge, the timer list of
 * libultra's timer code, and the statistics. Devices never get busy on their own: an RSP task completes at the next hardware step.
 */
#ifndef NATIVE_HW_H
#define NATIVE_HW_H

#include <stdint.h>
#include "native/platform.h"

typedef struct OSViMode OSViMode;
typedef struct OSScTask OSScTask;

typedef enum HwStat { HW_STAT_GFX_TASK, HW_STAT_AUDIO_TASK, HW_STAT_SWAP, HW_STAT_PI_DMA } HwStat;

typedef struct HwDevices {
    /* the VI shows a new frame buffer (the swap took effect at this retrace) */
    void (*present)(void *user, uint32_t framebuffer, const OSViMode *mode);
    /* an RSP task started: type 1 graphics, 2 audio */
    void (*sp_task)(void *user, const OSScTask *task, uint32_t type);
    /* raw cartridge bytes [rom, rom + len) into dst: 0 ok, -3 the range is code, else not served */
    int (*cart_read)(uint32_t rom, void *dst, uint32_t len);
    /* the word at cartridge offset rom as the program reads it (big-endian bytes made a value): 0 ok, else not served */
    int (*cart_read_word)(uint32_t rom, uint32_t *word);
    /* the COUNTER message of the video manager: the timer list's interrupt (__osTimerInterrupt) */
    void (*timer_interrupt)(void);
    /* osCreateViManager: the timer list is made (__osTimerServicesInit) */
    void (*timers_init)(void);
    void (*stat)(HwStat what);
    void *user;
} HwDevices;
void hw_devices_set(const HwDevices *d);
/* NEW: the game closed a frame's display list and is about to hand its graphics task to the scheduler (frame_task_submit): a host may
 * record the frame here, the scheduler's start of the task (sp_task) comes one to three fields later. NULL: none. View only: the hook
 * must not change the machine's state. */
extern void (*hw_gfx_task_submitted)(const OSScTask *task);

/* ---- the video interface */
void osCreateViManager(OSPri pri);
void osViSetMode(const OSViMode *mode);
void osViBlack(uint8_t active);
void osViSwapBuffer(uint32_t framebuffer);
uint32_t osViGetCurrentFramebuffer(void);
uint32_t osViGetNextFramebuffer(void);
void osViSetSpecialFeatures(uint32_t func);

/* ---- the RSP and the RDP */
/* the RSP's copy of the task osSpTaskLoad gives it (the original's tmp_task at 0x80036790): the sixteen words of the OSTask, its addresses physical */
typedef struct RspTask {
    uint32_t type, flags, ucode_boot, ucode_boot_size, ucode, ucode_size, ucode_data, ucode_data_size;
    uint32_t dram_stack, dram_stack_size, output_buff, output_buff_size, data_ptr, data_size, yield_data_ptr, yield_data_size;
} RspTask;
RspTask *hw_rsp_task(void);
void osSpTaskLoad(OSScTask *task);
void osSpTaskStartGo(OSScTask *task);
int32_t osSpTaskYielded(OSScTask *task);
void osSpTaskYield(void);
int32_t osDpSetNextBuffer(uint32_t buffer, uint64_t size);

/* ---- the PI */
void osCreatePiManager(OSPri pri, OSMesgQueue *cmd_queue, OSMesg *cmd_buffer, int32_t cmd_count);
int32_t osPiStartDma(OSIoMesg *mb, int32_t pri, int32_t direction, uint32_t dev_addr, void *dram, uint32_t nbytes, OSMesgQueue *mq);
int32_t osPiReadIo(uint32_t dev_addr, uint32_t *data);

/* ---- the processor */
void osInitialize(void);
uint32_t __osDisableInt(void);
void __osRestoreInt(uint32_t mask);
uint32_t osSetIntMask(uint32_t mask);
void __osSetCompare(uint32_t value);
void osWritebackDCacheAll(void);
extern uint64_t os_clock_rate;          /* osClockRate: 46.875 MHz after osInitialize */

void hw_vi_bss_clear(void);   /* a reset's .bss clear: the video manager's thread, queue and countdown to zero (hw.c) */
#endif
