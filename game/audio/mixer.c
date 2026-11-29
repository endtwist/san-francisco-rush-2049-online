/*
 * mixer — high-level MusyX v1 mixer: synthesises one audio task on the host.
 *
 * Replaces the RSP audio microcode stage (see mixer.h). It decodes the ADPCM
 * sample bytes each voice points at, resamples them at the voice pitch, applies
 * the four per-voice envelope ramps and mixes to float stereo.
 *
 * Voice contract (what the CPU engine writes per voice, an AudioCmd of native/types.h):
 *   u32 start[4]    Q16.16 gains for {left, right, send cc0, send e50}
 *                   (gain = (start >> 16) / 32768)
 *   s32 step[4]     added per DAC frame
 *   u16 phase       Q0.16 start phase; u16 rate Q4.12 source samples per DAC frame
 *   pieces[2]       {u32 ram[2], u16 len[2]}: ADPCM block bytes =
 *                   ram[0][0..len[0]) ++ ram[1][0..len[1]) (sample-cache lines); [0] is the
 *                   current position, [1] the loop-start blocks
 *   blocks_a/b      32-sample frames to decode from pieces[0] / [1]
 *   skip_a/b        skip >= 32: first block's A frame is skipped; the low
 *                   5 bits are the start offset inside the first frame
 *   u32 codebook    0x100-byte codebook (engine's codebook cache)
 *   u32 output      non-zero on the last voice: output buffer (ends list)
 *   u16 end_a, u16 end_b (restart: bit 15: index into the pieces[1] frames,
 *         else into pieces[0]'s), u16 loop_skip (start bias)
 * Positions are counted in decoded samples from the first decoded frame of
 * pieces[0]. These fields are the CPU->RSP data contract, not code from any
 * RSP implementation. A block is the native AudioBlock the engine hands to the platform layer
 * (audio_task_hand_off); the sample bytes are read through gc_mixer_sample_bytes.
 *
 * ROM: none (C helper)
 */
#include "../native/types.h"
#include "mixer.h"
#include "musyx_adpcm.h"

#define MAXFR   255
#define BUFS    (MAXFR * 32 + 64)
#define HIST    64

/* ---- the sample bytes: the host pointer of `n` bytes at the N64 physical address `phys` (set by the platform glue; audio_out.c) ---- */
const u8* (*gc_mixer_sample_bytes)(u32 phys, u32 n);

static const u8* sample_bytes(u32 phys, u32 n)
{
    return gc_mixer_sample_bytes(phys & 0x1FFFFFFFu, n);
}

/* ---- windowed-sinc table: sinc(x) * kaiser(x / ZC), x in [0, ZC] ---- */
#define GC_PI   3.14159265358979323846
#define ZC      8
#define TRES    1024
static float g_sinc[ZC * TRES + 2];
static int g_sinc_ready;

static double bessel_i0(double x)
{
    double s = 1, t = 1;
    int k;
    for (k = 1; k < 40; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; }
    return s;
}

static void sinc_init(void)
{
    const double beta = 8.0, ib = 1.0 / bessel_i0(beta);
    int i;
    if (g_sinc_ready) return;
    for (i = 0; i <= ZC * TRES + 1; i++) {
        double x = (double)i / TRES, w, s;
        double r = x / ZC;
        w = r >= 1.0 ? 0.0 : bessel_i0(beta * sqrt(1.0 - r * r)) * ib;
        s = x == 0 ? 1.0 : sin(GC_PI * x) / (GC_PI * x);
        g_sinc[i] = (float)(s * w);
    }
    g_sinc_ready = 1;
}

static float sinc_at(double x)
{
    double ax = fabs(x) * TRES;
    int i;
    double f;
    if (ax >= ZC * TRES) return 0.0f;
    i = (int)ax;
    f = ax - i;
    return (float)(g_sinc[i] + (g_sinc[i + 1] - g_sinc[i]) * f);
}

/* ---- one voice's decoded source ---- */
typedef struct {
    s16 a[BUFS];      /* catsrc[0] frames */
    s16 b[BUFS];      /* catsrc[1] frames */
    int na, nb;
    int end, restart, restart_in_b;
    s16 hist[HIST];   /* samples before index 0 (from the previous subframe) */
    int nhist;
} Src;


/* diagnostics: centre offset of the source position (see pos0) */
double gc_mixer_center_bias = 1.0;
u32 gc_mixer_voice_mask = 0xFFFFFFFFu;  /* diagnostics: voices to mix */
/* diagnostics: 0 = saturate the finished mix to s16 (the model), 1 = also
 * saturate after every voice's accumulation, -1 = off */
int gc_mixer_sat_mode = 0;

static void gather(const AudioPieces* pc, u8* dst, int cap, int* len)
{
    int n1 = pc->len[0], n2 = pc->len[1], n = 0;
    if (n1 > cap) n1 = cap;
    if (n1 > 0) { memcpy(dst, sample_bytes(pc->ram[0], (u32)n1), (size_t)n1); n = n1; }
    if (n2 > cap - n) n2 = cap - n;
    if (n2 > 0) { memcpy(dst + n, sample_bytes(pc->ram[1], (u32)n2), (size_t)n2); n += n2; }
    *len = n;
}

/* decode `frames` 32-sample frames from ADPCM block bytes, starting with the
 * B frame of the first block when skip >= 32 */
static int decode_frames(const u8* bytes, int len, const s16 book[128], int frames, int skip, s16* out)
{
    int f, n = 0, sub = skip >= 32 ? 1 : 0, blk = 0;
    for (f = 0; f < frames; f++) {
        const u8* b = bytes + blk * 40;
        if (blk * 40 + 40 > len) break;
        if (sub == 0) musyx_decode_frame(b + 0, b + 8, book, out + n);
        else          musyx_decode_frame(b + 4, b + 24, book, out + n);
        n += 32;
        if (++sub == 2) { sub = 0; blk++; }
    }
    return n;
}

static int decode_pcm(const u8* bytes, int len, s16* out, int cap)
{
    int i, n = len / 2;
    if (n > cap) n = cap;
    for (i = 0; i < n; i++) out[i] = (s16)(bytes[2 * i] << 8 | bytes[2 * i + 1]);
    return n;
}

/* sample at integer index k of the voice's traversal space */
static float fetch(const Src* s, long k)
{
    if (k >= s->end) {
        long j = s->restart + (k - s->end);
        if (s->restart_in_b) return j >= 0 && j < s->nb ? s->b[j] : 0.0f;
        /* loop inside the catsrc[0] frames: may wrap more than once per subframe */
        if (s->end > s->restart) j = s->restart + (k - s->end) % (s->end - s->restart);
        k = j;
        if (k >= s->end) return 0.0f;
    }
    if (k < 0) {
        long h = s->nhist + k;
        if (h >= 0 && h < s->nhist) return s->hist[h];
        return s->na ? s->a[0] : 0.0f;
    }
    return k < s->na ? s->a[k] : (s->na ? s->a[s->na - 1] : 0.0f);
}

static float interp(const Src* s, double pos, int mode, double fc)
{
    long k = (long)floor(pos);
    double f = pos - (double)k;
    if (mode == GC_MIX_INTERP_CUBIC) {
        float y0 = fetch(s, k - 1), y1 = fetch(s, k), y2 = fetch(s, k + 1), y3 = fetch(s, k + 2);
        double c1 = 0.5 * (y2 - y0);
        double c2 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
        double c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2);
        return (float)(((c3 * f + c2) * f + c1) * f + y1);
    } else {
        int half = (int)ceil(ZC / fc), t;
        double acc = 0, wsum = 0;
        if (half > 32) half = 32;
        for (t = -half + 1; t <= half; t++) {
            double w = sinc_at(((double)t - f) * fc);
            acc += w * fetch(s, k + t);
            wsum += w;
        }
        return (float)(wsum != 0 ? acc / wsum : 0);
    }
}

void gc_mixer_init(GcMixer* m, double out_rate, int interp_mode)
{
    memset(m, 0, sizeof *m);
    m->out_rate = out_rate;
    m->interp = interp_mode;
    m->gain = 1.0f;
    m->effects = 1;
    sinc_init();
}

/* Recover history for a voice: find the previous subframe's traversal tail
 * whose samples line up with this subframe's first decoded frame. */
static void attach_history(Src* s, const s16* tail, int ntail)
{
    int d, i, best = -1;
    s->nhist = 0;
    if (ntail < 32 || s->na < 32) return;
    for (d = ntail - 32; d >= 0; d--) {
        for (i = 0; i < 32; i++) if (tail[d + i] != s->a[i]) break;
        if (i == 32) { best = d; break; }
    }
    if (best <= 0) return;
    s->nhist = best < HIST ? best : HIST;
    memcpy(s->hist, tail + best - s->nhist, (size_t)s->nhist * sizeof(s16));
}

static void save_tail(const Src* s, s16* tail, int* ntail, double pos_last)
{
    long k1 = (long)floor(pos_last) + ZC + 2, k0 = k1 - 512, k;
    int n = 0;
    if (k0 < -s->nhist) k0 = -s->nhist;
    for (k = k0; k < k1 && n < 512; k++) tail[n++] = (s16)fetch(s, k);
    *ntail = n;
}

static Src g_src;   /* scratch; the mixer is not re-entrant */

int gc_mixer_render_block(GcMixer* m, const AudioBlock* blk, float* out, int cap)
{
    double ratio = m->out_rate > 0 ? GC_MIXER_N64_RATE / m->out_rate : 1.0;
    double tau0 = m->out_rate > 0 ? m->phase : 0.0;
    int nout = 0, v, i;
    double t;
    float send0[GC_MIXER_SUBFRAME + 1];

    /* Release offsets: the block's voice mask (changed) names the voices
     * that stopped; each one's last mixed value is added to a per-mix offset
     * that then decays by 0xF850/0x10000 per subframe, so a voice cut off
     * mid-wave fades out instead of clicking (observed in
     * emulator recordings). The offset is a DC level on L/R. */
    {
        u32 mask = blk->changed;
        int k;
        if (blk->loop != NULL) m->fx_seen++;
        m->base_prev[0] = m->base[0];
        m->base_prev[1] = m->base[1];
        for (v = 0; v < 32; v++)
            if (mask >> v & 1u)
                for (k = 0; k < 4; k++) m->base[k] += m->last[v][k];
        for (k = 0; k < 4; k++) m->base[k] *= 63568.0 / 65536.0;
    }

    for (t = tau0; t < GC_MIXER_SUBFRAME - 1e-9; t += ratio) nout++;
    if (nout > cap) nout = cap;
    memset(out, 0, (size_t)nout * 2 * sizeof(float));
    memset(send0, 0, sizeof send0);
    m->voices_last = 0;

    for (i = 0; i < nout; i++) {
        double tau = tau0 + i * ratio, w;
        /* N64 rate: constant per subframe like the original; host rate: ramp
         * from the previous level so the decay has no 115 Hz staircase */
        w = m->out_rate > 0 ? tau / GC_MIXER_SUBFRAME : 1.0;
        out[2 * i]     += (float)(m->base_prev[0] + (m->base[0] - m->base_prev[0]) * w);
        out[2 * i + 1] += (float)(m->base_prev[1] + (m->base[1] - m->base_prev[1]) * w);
    }

    /* surround feed of the previous subframe's cc0 send into L / -R */
    if (m->effects) {
        for (i = 0; i < nout; i++) {
            double tau = tau0 + i * ratio;
            int k = (int)tau;
            double f = tau - k, c0, c1;
            if (k >= GC_MIXER_SUBFRAME) k = GC_MIXER_SUBFRAME - 1;
            c0 = m->cc0_carry[k];
            c1 = k + 1 < GC_MIXER_SUBFRAME ? m->cc0_carry[k + 1] : c0;
            out[2 * i]     += (float)(c0 + (c1 - c0) * f);
            out[2 * i + 1] -= (float)(c0 + (c1 - c0) * f);
        }
    }

    for (v = 0; v < 32; v++) {
        const AudioCmd* vc = &blk->cmd[v];
        u32 outp = vc->output;
        int n0 = vc->pieces[0].len[0];
        if (n0 && (gc_mixer_voice_mask >> v & 1u)) {
            Src* s = &g_src;
            u8 bytes[MAXFR * 20 + 80];
            s16 book[128];
            int len, fr0 = vc->blocks_a, fr1 = vc->blocks_b;
            int sk0 = vc->skip_a, sk1 = vc->skip_b;
            double pq = vc->phase / 65536.0;
            double step = vc->rate / 4096.0;
            double env[4], des[4], pos0, fc;
            int e, rst = vc->end_b;
            for (e = 0; e < 4; e++) {
                env[e] = (double)(s32)vc->start[e] / 65536.0 / 32768.0;
                des[e] = (double)(s32)vc->step[e] / 65536.0 / 32768.0;
            }
            musyx_load_codebook(sample_bytes(vc->codebook, 0x100), book);
            gather(&vc->pieces[0], bytes, sizeof bytes, &len);
            if (fr0) s->na = decode_frames(bytes, len, book, fr0, sk0, s->a);
            else     s->na = decode_pcm(bytes, len, s->a, BUFS);
            s->nb = 0;
            if (fr1 || vc->pieces[1].len[0]) {
                gather(&vc->pieces[1], bytes, sizeof bytes, &len);
                if (fr1) s->nb = decode_frames(bytes, len, book, fr1, sk1, s->b);
                else if (!fr0) s->nb = decode_pcm(bytes, len, s->b, BUFS);
            }
            s->end = vc->end_a;
            s->restart_in_b = (rst & 0x8000) != 0;
            s->restart = rst & 0x7FFF;
            attach_history(s, m->tail[v], m->ntail[v]);

            /* position of DAC frame i: start + bias + (frac + i*step); +1 puts
             * the sample on the centre of the 4-tap window the RSP reads */
            pos0 = (double)(sk0 & 31) + vc->loop_skip + gc_mixer_center_bias + pq;
            fc = step * ratio > 1.0 ? 1.0 / (step * ratio) : 1.0;
            for (i = 0; i < nout; i++) {
                double tau = tau0 + i * ratio;
                float x = interp(s, pos0 + step * tau, m->interp, fc);
                out[2 * i]     += (float)(x * (env[0] + des[0] * tau));
                out[2 * i + 1] += (float)(x * (env[1] + des[1] * tau));
            }
            if (gc_mixer_sat_mode == 1)
                for (i = 0; i < 2 * nout; i++) out[i] = out[i] > 32767.0f ? 32767.0f : out[i] < -32768.0f ? -32768.0f : out[i];
            if (m->effects) {
                for (i = 0; i < GC_MIXER_SUBFRAME; i++) {
                    float x = interp(s, pos0 + step * i, GC_MIX_INTERP_CUBIC, 1.0);
                    send0[i] += (float)(x * (env[2] + des[2] * i));
                }
            }
            {
                /* value of DAC frame 191 per mix (for the release offset) */
                float xl = interp(s, pos0 + step * (GC_MIXER_SUBFRAME - 1), GC_MIX_INTERP_CUBIC, 1.0);
                for (e = 0; e < 4; e++) {
                    double y = xl * (env[e] + des[e] * (GC_MIXER_SUBFRAME - 1));
                    m->last[v][e] = (float)(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
                }
            }
            save_tail(s, m->tail[v], &m->ntail[v], pos0 + step * GC_MIXER_SUBFRAME);
            m->voices_last++;
        } else {
            m->ntail[v] = 0;
        }
        if (outp) break;
    }
    for (i = 0; i < GC_MIXER_SUBFRAME; i++) m->cc0_carry[i] = send0[i];
    /* The game's mix is s16: wherever the summed voices leave the s16 range the reference
     * output (the emulator's RSP) holds exactly 32767 / -32768 (98 % of its full-scale samples
     * coincide with a float sum outside s16; clamping them gives 1.4 k rms error there, s16
     * wrap-around 60 k). So the finished mix saturates to s16 here, before
     * the host's master gain (a volume control, 1.0 = N64 level). */
    for (i = 0; i < 2 * nout; i++) {
        float y = out[i];
        if (gc_mixer_sat_mode >= 0) y = y > 32767.0f ? 32767.0f : y < -32768.0f ? -32768.0f : y;
        out[i] = y / 32768.0f * m->gain;
    }
    if (m->out_rate > 0) {
        t = tau0 + nout * ratio;
        m->phase = t - GC_MIXER_SUBFRAME;
    }
    return nout;
}

int gc_mixer_render_task(GcMixer* m, const AudioBlock* blocks, u32 nblocks, float* out, int cap)
{
    u32 b;
    int n = 0;
    for (b = 0; b < nblocks && b < 8; b++)
        n += gc_mixer_render_block(m, &blocks[b], out + 2 * n, cap - n);
    return n;
}

/* the mixer's own statics (the resampler's table, built on first use, and the per-voice scratch): per-machine view state, which rollback
 * snapshots leave out (audio_out.c gc_audio_view_regions) */
void gc_mixer_view_regions(void (*region)(void* user, const void* p, size_t n), void* user)
{
    region(user, g_sinc, sizeof g_sinc);
    region(user, &g_sinc_ready, sizeof g_sinc_ready);
    region(user, &g_src, sizeof g_src);
    region(user, (const void*)&gc_mixer_sample_bytes, sizeof gc_mixer_sample_bytes);   /* set when the host starts its audio */
}
