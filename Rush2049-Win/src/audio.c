/* Rush2049-Win/src/audio.c — SDL audio output for gamecore's high-level MusyX
 * mixer (port of Audio/AudioOutput.swift, references/audio-musyx.md).
 *
 * Pull model: the SDL audio callback (its own thread) calls gcb_audio_render,
 * which copies float stereo frames out of the lock-free ring the game thread
 * fills each time the game starts a MusyX audio task. No game logic here:
 * what plays is whatever the game's MusyX engine wrote into its audio tasks,
 * synthesised by game/audio/mixer.c.
 *
 * Env: RUSH_AUDIO=0 disables output; RUSH_AUDIO_GAIN=<linear> master gain;
 * RUSH_AUDIO_REC=<file.wav> records what the device pulls (16-bit WAV at quit,
 * up to 10 minutes). */
#include "audio.h"
#include "gcb.h"
#include "util.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SDL_AudioDeviceID g_dev;
static int g_rate, g_prime, g_priming = 1, g_running;
static float *g_rec;
static long g_rec_cap, g_rec_n;
static const char *g_rec_path;

static void SDLCALL callback(void *ud, Uint8 *stream, int len)
{
    (void)ud;
    float *out = (float *)stream;
    int total = len / (int)(2 * sizeof(float));
    int avail = gcb_audio_buffered();
    /* jitter buffer: consume only once `prime` frames (~50 ms) are queued; a
     * callback that cannot be served whole outputs silence and re-primes, so
     * the game's sample stream is never split by partial underrun fill */
    if (g_priming && avail >= g_prime) g_priming = 0;
    if (g_priming || avail < total) {
        g_priming = 1;
        memset(stream, 0, (size_t)len);
        return;
    }
    int done = 0;
    while (done < total) {
        int n = total - done;
        if (n > 4096) n = 4096;
        gcb_audio_render(out + 2 * done, n);   /* zero-fills on underrun */
        if (g_rec && g_rec_n + n <= g_rec_cap) {
            memcpy(g_rec + 2 * g_rec_n, out + 2 * done, (size_t)n * 2 * sizeof(float));
            g_rec_n += n;
        }
        if (app_background()) memset(out + 2 * done, 0, (size_t)n * 2 * sizeof(float));   /* background: silent */
        done += n;
    }
}

int audio_start(void)
{
    if (g_running) return 1;
    const char *e = getenv("RUSH_AUDIO");
    if (e && e[0] == '0') return 0;
    /* background mode is silent: the mixer is set up as usual (the game's audio tasks feed it each tick; a full ring drops
     * frames, the sim never waits on it) but no device is opened. With RUSH_AUDIO_REC the device is pulled and handed zeros. */
    if (app_background() && !(getenv("RUSH_AUDIO_REC") && *getenv("RUSH_AUDIO_REC"))) {
        gcb_audio_init(48000.0, 1);   /* GC_MIX_INTERP_SINC */
        const char *g = getenv("RUSH_AUDIO_GAIN");
        if (g) gcb_audio_set_gain((float)atof(g));
        fprintf(stderr, "[audio] background mode, no output device opened\n");
        return 0;
    }
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) { fprintf(stderr, "[audio] SDL audio init failed: %s\n", SDL_GetError()); return 0; }
    SDL_AudioSpec want, have;
    memset(&want, 0, sizeof want);
    want.freq = 48000;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 512;
    want.callback = callback;
    g_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    if (!g_dev) { fprintf(stderr, "[audio] open failed: %s\n", SDL_GetError()); return 0; }
    g_rate = have.freq > 0 ? have.freq : 48000;
    g_prime = (int)(g_rate * 0.05);
    gcb_audio_init((double)g_rate, 1);   /* GC_MIX_INTERP_SINC */
    const char *g = getenv("RUSH_AUDIO_GAIN");
    if (g) gcb_audio_set_gain((float)atof(g));
    g_rec_path = getenv("RUSH_AUDIO_REC");
    if (g_rec_path && *g_rec_path) {
        g_rec_cap = (long)g_rate * 600;
        g_rec = (float *)malloc((size_t)g_rec_cap * 2 * sizeof(float));
    }
    SDL_PauseAudioDevice(g_dev, 0);
    g_running = 1;
    fprintf(stderr, "[audio] running at %d Hz (gamecore mixer, decompiled MusyX engine driven per tick, references/audio-musyx.md)\n", g_rate);
    return 1;
}

static void put16(FILE *f, unsigned v) { fputc((int)(v & 0xFF), f); fputc((int)(v >> 8 & 0xFF), f); }
static void put32(FILE *f, unsigned long v) { put16(f, (unsigned)(v & 0xFFFF)); put16(f, (unsigned)(v >> 16)); }

void audio_stop(void)
{
    if (!g_running) return;
    SDL_CloseAudioDevice(g_dev);
    g_running = 0;
    if (g_rec && g_rec_path) {
        FILE *f = fopen(g_rec_path, "wb");
        if (f) {
            unsigned long n = (unsigned long)g_rec_n;
            fwrite("RIFF", 1, 4, f); put32(f, 36 + n * 4); fwrite("WAVEfmt ", 1, 8, f);
            put32(f, 16); put16(f, 1); put16(f, 2); put32(f, (unsigned long)g_rate); put32(f, (unsigned long)g_rate * 4); put16(f, 4); put16(f, 16);
            fwrite("data", 1, 4, f); put32(f, n * 4);
            for (unsigned long i = 0; i < 2 * n; i++) {
                float x = g_rec[i] * 32768.0f;
                x = x < 0 ? x - 0.5f : x + 0.5f;
                int s = x > 32767 ? 32767 : x < -32768 ? -32768 : (int)x;
                put16(f, (unsigned)(s & 0xFFFF));
            }
            fclose(f);
            fprintf(stderr, "[audio] recorded %lu frames -> %s (underrun fill %u, dropped %u; audio tasks %ld)\n", n, g_rec_path,
                    gcb_audio_underruns(), gcb_audio_dropped(), gcb_audio_tasks());
        }
    }
}

const char *audio_status(void)
{
    static char s[128];
    if (!g_running) return "audio off";
    snprintf(s, sizeof s, "audio %dk tasks %ld buf %d underruns %u", g_rate / 1000, gcb_audio_tasks(), gcb_audio_buffered(), gcb_audio_underruns());
    return s;
}
