/*
 * snd_audio_frame — MusyX: the audio frame callback, run on the audio
 * thread.
 *
 * Enters the critical section, reads
 * how far the AI has played (the ring buffer index of the buffer playing)
 * and, if the engine is running, updates the 3D emitters (s3dHandle). Once
 * the first position has been recorded it waits for the previous DMA list,
 * resets it, ages the codebook cache and starts
 * a new frame. If the play position has moved it latches the voice positions
 * and builds subframes (hw_subframe_process, 192 frames each, at most the
 * number a frame holds) from the last built buffer up to the play position,
 * wrapping around the ring, starts the DMA list and counts the buffers down
 * in hw.frame_callback_drain. It then flushes the stream buffers, switches to the other
 * frame command buffer, waits for the previous audio task, submits the new
 * one with hw_task_submit_frame() and runs streamHandle(). Finally it leaves
 * the critical section.
 *
 * ROM: 0x80013DEC (780 bytes)
 *
 * NEW (the online version): the frame builds up to snd_frame_lead AI buffers past the play position (the lead counts buffers since the match
 * began, so only its residue in the ring matters). The sequencer, the synth and the voices step per subframe built, so a frame that builds more
 * subframes makes more sound at the same pitch and tempo: the host raises the lead while an online match's clock runs slower than the wall
 * clock (web/online: the host slows it for a lagging peer), and the music and every voice stay at real time. The lead is the machine's
 * own (a view region, race/view_state.c; the sound driver's state is the view's); 0 in every local game, the original's frame.
 */
#include "native/types.h"
#include "musyx_native.h"
#include "musyx.h"


/* snd_audio_frame. The two optional hooks of the hw block (hw.pre_frame_hook, hw.frame_hook) are written only with 0, so
 * their calls are gone; hw.last_built_index is the ring index built up to, hw.ai_playing_index / hw.ai_ring_24 the AI position, hw.ai_buffer_count the ring
 * size, hw.sfd_block_count the subframes one frame holds, hw.frame_callback_drain the buffers still to play. */
u32 snd_frame_lead;

void snd_frame_lead_region(const void **p, size_t *n)
{
    *p = &snd_frame_lead;
    *n = sizeof snd_frame_lead;
}

void snd_audio_frame(void)
{
    u16 index;
    u16 offset;
    u16 count;
    u16 target;
    hwIRQEnterCritical();
    if (hw.ai_playing_index == 0)
        target = (u16)(hw.ai_buffer_count - 1);
    else
        target = (u16)(hw.ai_playing_index - 1);
    if (snd_frame_lead != 0 && hw.ai_buffer_count != 0)   /* NEW (online): ahead of the play position by the lead */
        target = (u16)((target + snd_frame_lead % hw.ai_buffer_count) % hw.ai_buffer_count);
    if (snd_engine.initialized != 0)
        s3dHandle();
    if (hw.last_built_index != 0xFFFF) {
        hw_dma_wait();
        hw_dma_list_reset();
        hw_codebook_cache_age();
        hw_frame_begin();
        if (target != hw.last_built_index) {
            hw_voice_positions_latch();
            offset = 0;
            count = 0;
            if (hw.last_built_index < target) {
                for (index = hw.last_built_index; index < target && count < hw.sfd_block_count; ) {
                    hw_subframe_process(index++, offset);
                    offset = (u16)(offset + 192);
                    count++;
                }
            } else {
                for (index = hw.last_built_index; index < hw.ai_buffer_count && count < hw.sfd_block_count; ) {
                    hw_subframe_process(index++, offset);
                    offset = (u16)(offset + 192);
                    count++;
                }
                for (index = 0; index < target && count < hw.sfd_block_count; ) {
                    hw_subframe_process(index++, offset);
                    offset = (u16)(offset + 192);
                    count++;
                }
            }
            hw_dma_list_start();
            hw.frame_callback_drain = (s16)(hw.frame_callback_drain - count);
            hw.last_built_index = index;
        }
        stream_buffers_flush();
        index = (u16)(hw.sfd_buffer_index ^ 1);
        hw.sfd_used_ptr = index == 0 ? &hw.sfd_used0 : &hw.sfd_used1;
        hw.sfd_current = index == 0 ? hw.sfd_buffer0 : hw.sfd_buffer1;
        hw_task_wait();
        hw_task_submit_frame();
        hw.sfd_buffer_index = (u8)(hw.sfd_buffer_index ^ 1);
        if (snd_engine.initialized != 0)
            streamHandle();
    } else {
        hw.last_built_index = target;
    }
    hwIRQLeaveCritical();
}
