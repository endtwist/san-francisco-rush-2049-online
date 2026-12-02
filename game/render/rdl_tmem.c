/*
 * rdl_tmem — 4 KB TMEM emulation, tile decode and texture keys.
 *
 * Loads write TMEM and draws decode the tiles they sample; the renderer's
 * texture cache works on the same model. A texture key is the first 8 bytes
 * of a SHA-256 over the decoded texels (see the key comment below).
 *
 * TMEM model (RDP behaviour as documented by the N64 programming manual):
 *  - 512 x 64-bit words; tile.tmem is a word address, tile.line a row pitch in
 *    words.
 *  - LOADBLOCK writes consecutive words; word j is on an "odd line" when
 *    ((j*dxt) >> 11) & 1, and odd-line words are stored with their 32-bit
 *    halves swapped. LOADTILE swaps odd rows the same way. Sampling odd rows
 *    reads byte address ^ 4, which undoes the swap (dxt == 0 data is stored
 *    pre-interleaved in memory).
 *  - 32-bit texels are split: RG in the low 2 KB, BA at +0x800.
 *  - LOADTLUT writes each 16-bit entry quadricated (4 copies per word) at the
 *    tile's tmem; entry i of the palette lives at byte 0x800 + 8*i.
 *
 * ROM: none (C helper)
 */
#include "rdl_internal.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static void note_load(RdlCtx *c, const RdlLoad *l)
{
    RdlLoad *d;
    if (c->nloads < RDL_TMEM_LOADS) d = &c->loads[c->nloads++];
    else { memmove(c->loads, c->loads + 1, sizeof(RdlLoad) * (RDL_TMEM_LOADS - 1)); d = &c->loads[RDL_TMEM_LOADS - 1]; }
    *d = *l;
    d->serial = ++c->load_serial;
}

static inline void mark(RdlCtx *c, uint32_t byte)
{
    uint32_t w = (byte & 0xFFF) >> 3;
    c->tmem_word_load[w] = c->load_serial + 1;
    c->tmem_word_ident[w] = c->load_ident;
}

static inline uint64_t mix64(uint64_t h, uint64_t v)
{
    h = (h ^ v) * 0xBF58476D1CE4E5B9ull;
    return h ^ (h >> 31);
}

/* The ident of a load command (w0, w1) now: everything the load reads besides the frame's memory, which stays as it is for the whole
 * frame. Two loads of one ident in a frame write the same bytes to the same TMEM words (rdl_tex_for_tile's memo). */
static void begin_load(RdlCtx *c, uint32_t w0, uint32_t w1)
{
    const RdlTileState *t = &c->tile[(w1 >> 24) & 7];
    uint64_t h = mix64(0x2049u, ((uint64_t)w0 << 32) | w1);
    h = mix64(h, ((uint64_t)c->timg << 32) | ((uint32_t)c->timg_w << 16) | ((uint32_t)c->timg_fmt << 8) | c->timg_siz);
    h = mix64(h, ((uint64_t)t->tmem << 32) | ((uint32_t)t->line << 16) | ((uint32_t)t->siz << 8) | t->fmt);
    c->load_ident = h ? h : 1;
}

/* one 64-bit word from src to TMEM word dst (a multiple of 8: a tile's TMEM address is in words), its halves swapped for an odd line */
static void tmem_put_word(RdlCtx *c, uint32_t dst, uint32_t src, int swap)
{
    uint8_t b[8];
    rdl_read(c, src, b, 8);
    uint8_t *d = c->tmem + (dst & 0xFF8);
    if (swap) { memcpy(d, b + 4, 4); memcpy(d + 4, b, 4); }
    else memcpy(d, b, 8);
    mark(c, dst);
}

void rdl_tmem_loadblock(RdlCtx *c, uint32_t w0, uint32_t w1)
{
    begin_load(c, w0, w1);
    const RdlTileState *t = &c->tile[(w1 >> 24) & 7];
    uint32_t uls = (w0 >> 12) & 0xFFF, ult = w0 & 0xFFF;
    uint32_t lrs = (w1 >> 12) & 0xFFF, dxt = w1 & 0xFFF;
    /* the 12-bit fields wrap; TMEM holds 4 KB, so no LOADBLOCK can deposit
     * more than 2048 texels (4096 bytes at 16 bit) — bound the copy there.
     * A garbage command (lrs < uls: seen when ported per-frame code wrote a
     * stray word into a scene DL) otherwise asked for
     * ~2^32 texels and took seconds per frame. */
    uint32_t texels = ((lrs - uls) & 0xFFFu) + 1;
    if (texels > 2048) texels = 2048;
    uint32_t siz = c->timg_siz;
    uint32_t bytes = (texels << siz) >> 1;
    uint32_t src = c->timg + (((ult * c->timg_w + uls) << siz) >> 1);
    uint32_t dst = (uint32_t)t->tmem * 8;
    uint32_t words = (bytes + 7) / 8;
    /* recording pass: the texture CRC of a tile read out of this block reads up to two TMEM images of source rows (32-bit texels at a doubled
     * stride), the build of the frame finds those pages */
    if (c->touch) rdl_mem_touch(c->mem, src, 0x4800u);
    if (siz == 3) {
        /* 32-bit: texel i -> RG at low half, BA at high half */
        for (uint32_t i = 0; i < texels; i++) {
            uint32_t j = i / 2;
            int odd = (int)(((j * dxt) >> 11) & 1);
            uint32_t a = ((dst + i * 2) ^ (odd ? 4u : 0u)) & 0x7FF;
            uint32_t s = src + i * 4;
            c->tmem[a] = rdl_r8(c, s); c->tmem[a + 1] = rdl_r8(c, s + 1);
            c->tmem[0x800 + a] = rdl_r8(c, s + 2); c->tmem[0x800 + a + 1] = rdl_r8(c, s + 3);
            mark(c, a); mark(c, 0x800 + a);
        }
    } else {
        for (uint32_t j = 0; j < words; j++) {
            int odd = (int)(((j * dxt) >> 11) & 1);
            tmem_put_word(c, dst + 8 * j, src + 8 * j, odd);
        }
    }
    RdlLoad l = { 0 };
    l.src = src; l.tmem_lo = (uint16_t)dst; l.tmem_hi = (uint16_t)(dst + (siz == 3 ? bytes / 2 : bytes));
    l.siz = (uint8_t)siz; l.kind = 0; l.timg_w = c->timg_w; l.dxt = (uint16_t)dxt;
    note_load(c, &l);
}

/* LOADTILE: every row r (0..h-1) of the rectangle is written in order to
 * TMEM byte (dst + r*pitch + k) & 0xFFF (32-bit: the halves at & 0x7FF and
 * + 0x800), odd rows with their 32-bit word halves swapped (^ 4) — the
 * hardware's destination wrap: later rows / bytes that wrap land on earlier
 * ones and win. Bounded without changing that result: rows r and r + 2T
 * (T = M / gcd(pitch mod M, M), M the wrap modulus) write the same TMEM bytes
 * with the same swap, so only the last 2T rows can survive; inside a row, byte
 * k and k + 4096 land on the same byte, so only the last 4096 bytes of a row
 * survive (a row is at most 1024 texels = 2048 bytes at 16 bit, so that bound
 * never cuts real data). (No captured frame
 * issues LOADTILE.) */
static uint32_t gcd_u32(uint32_t a, uint32_t b) { while (b) { uint32_t t = a % b; a = b; b = t; } return a; }
void rdl_tmem_loadtile(RdlCtx *c, uint32_t w0, uint32_t w1)
{
    begin_load(c, w0, w1);
    const RdlTileState *t = &c->tile[(w1 >> 24) & 7];
    uint32_t uls = ((w0 >> 12) & 0xFFF) >> 2, ult = (w0 & 0xFFF) >> 2;
    uint32_t lrs = ((w1 >> 12) & 0xFFF) >> 2, lrt = (w1 & 0xFFF) >> 2;
    uint32_t w = ((lrs - uls) & 0x3FFu) + 1, h = ((lrt - ult) & 0x3FFu) + 1, siz = c->timg_siz;   /* 10-bit texel coords wrap */
    uint32_t row_bytes = (w << siz) >> 1;
    uint32_t pitch = (uint32_t)t->line * 8;
    uint32_t dst = (uint32_t)t->tmem * 8;
    uint32_t M = siz == 3 ? 0x800u : 0x1000u;
    uint32_t period2 = 2u * (M / gcd_u32(pitch % M, M));
    uint32_t r0 = h > period2 ? h - period2 : 0;
    if (c->touch) {   /* the texture CRC reads rows of the tile at the source image's pitch */
        uint32_t span = h * (((uint32_t)c->timg_w << siz) >> 1);
        rdl_mem_touch(c->mem, c->timg + ((((ult * c->timg_w + uls)) << siz) >> 1), span > 0x100000u ? 0x100000u : span);
    }
    uint32_t k0 = row_bytes > 4096 ? row_bytes - 4096 : 0;
    for (uint32_t r = r0; r < h; r++) {
        uint32_t src = c->timg + ((((ult + r) * c->timg_w + uls) << siz) >> 1);
        if (siz == 3) {
            for (uint32_t i = 0; i < w; i++) {
                uint32_t a = ((dst + r * pitch + i * 2) ^ ((r & 1) ? 4u : 0u)) & 0x7FF;
                uint32_t s = src + i * 4;
                c->tmem[a] = rdl_r8(c, s); c->tmem[a + 1] = rdl_r8(c, s + 1);
                c->tmem[0x800 + a] = rdl_r8(c, s + 2); c->tmem[0x800 + a + 1] = rdl_r8(c, s + 3);
                mark(c, a); mark(c, 0x800 + a);
            }
        } else {
            for (uint32_t k = k0; k < row_bytes; k++) {
                uint32_t a = ((dst + r * pitch + k) ^ ((r & 1) ? 4u : 0u)) & 0xFFF;
                c->tmem[a] = rdl_r8(c, src + k);
                mark(c, a);
            }
        }
    }
    RdlLoad l = { 0 };
    l.src = c->timg + (((ult * c->timg_w + uls) << siz) >> 1);
    l.tmem_lo = (uint16_t)dst; l.tmem_hi = (uint16_t)(dst + pitch * h);
    l.siz = (uint8_t)siz; l.kind = 1; l.timg_w = c->timg_w; l.rows = (uint16_t)h;
    l.row_bytes = ((uint32_t)c->timg_w << siz) >> 1;
    note_load(c, &l);
}

void rdl_tmem_loadtlut(RdlCtx *c, uint32_t w0, uint32_t w1)
{
    begin_load(c, w0, w1);
    const RdlTileState *t = &c->tile[(w1 >> 24) & 7];
    uint32_t sl = ((w0 >> 12) & 0xFFF) >> 2, sh = ((w1 >> 12) & 0xFFF) >> 2;
    uint32_t count = sh - sl + 1;
    uint32_t src = c->timg + sl * 2;
    uint32_t dst = (uint32_t)t->tmem * 8;
    for (uint32_t i = 0; i < count && i < 256; i++) {
        uint8_t hi = rdl_r8(c, src + 2 * i), lo = rdl_r8(c, src + 2 * i + 1);
        for (int q = 0; q < 4; q++) {
            c->tmem[(dst + 8 * i + 2 * q) & 0xFFF] = hi;
            c->tmem[(dst + 8 * i + 2 * q + 1) & 0xFFF] = lo;
        }
        mark(c, dst + 8 * i);
    }
    RdlLoad l = { 0 };
    l.src = src; l.tmem_lo = (uint16_t)dst; l.tmem_hi = (uint16_t)(dst + 8 * count);
    l.siz = 2; l.kind = 2; l.timg_w = c->timg_w; l.rows = (uint16_t)count;
    note_load(c, &l);
}

/* ---- tile decode ------------------------------------------------------------ */

static const RdlLoad *covering_load(const RdlCtx *c, uint32_t byte, int tlut)
{
    for (int i = c->nloads - 1; i >= 0; i--) {
        const RdlLoad *l = &c->loads[i];
        if ((l->kind == 2) != (tlut != 0)) continue;
        if (byte >= l->tmem_lo && byte < l->tmem_hi) return l;
    }
    return NULL;
}

/* Rice CalculateRDRAMCRC (C path) over the big-endian image, reproducing its
 * host-endian u32 reads from mupen's word-swapped memory. */
static uint32_t rice_crc(const RdlCtx *c, uint32_t addr, uint32_t w, uint32_t h, uint32_t size, uint32_t pitch)
{
    int32_t bpl = (int32_t)(((w << size) + 1) / 2);
    uint32_t crc = 0, p = addr, esi = 0;
    for (int32_t y = (int32_t)h - 1; y >= 0; y--) {
        esi = 0;
        for (int32_t x = bpl - 4; x >= 0; x -= 4) {
            uint32_t o = p + (uint32_t)x;
            if (o & 3) {
                esi = 0;
                for (int k = 0; k < 4; k++) esi |= (uint32_t)rdl_r8(c, (o + k) ^ 3) << (8 * k);
            } else esi = rdl_r32(c, o);
            esi ^= (uint32_t)x;
            crc = (crc << 4) + ((crc >> 28) & 15) + esi;
        }
        crc += esi ^ (uint32_t)y;
        p += pitch;
    }
    return crc;
}

static inline uint8_t c5(uint32_t v) { v &= 31; return (uint8_t)((v << 3) | (v >> 2)); }

/* ---- SHA-256 (FIPS 180-4) for the texture key ------------------ */
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; } Sha256;
/* K[13] is written in decimal: it is a round constant, and a hex word of the 0x80 page reads as a console address to the audit */
static const uint32_t SHA_K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,2162078206u,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
#define RDL_ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void sha_block(Sha256 *c, const uint8_t *p)
{
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++)
        w[i] = w[i - 16] + (RDL_ROR(w[i - 15], 7) ^ RDL_ROR(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
               (RDL_ROR(w[i - 2], 17) ^ RDL_ROR(w[i - 2], 19) ^ (w[i - 2] >> 10));
    memcpy(v, c->h, sizeof v);
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (RDL_ROR(v[4], 6) ^ RDL_ROR(v[4], 11) ^ RDL_ROR(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + SHA_K[i] + w[i];
        uint32_t t2 = (RDL_ROR(v[0], 2) ^ RDL_ROR(v[0], 13) ^ RDL_ROR(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof *v);
        v[4] += t1; v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) c->h[i] += v[i];
}
static void sha_init(Sha256 *c)
{
    static const uint32_t iv[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    memcpy(c->h, iv, sizeof iv); c->len = 0; c->n = 0;
}
static void sha_update(Sha256 *c, const void *data, size_t len)
{
    const uint8_t *p = data;
    c->len += len;
    while (c->n == 0 && len >= 64) { sha_block(c, p); p += 64; len -= 64; }   /* whole blocks straight from the data */
    while (len) {
        size_t k = 64 - c->n < len ? 64 - c->n : len;
        memcpy(c->buf + c->n, p, k); c->n += k; p += k; len -= k;
        if (c->n == 64) { sha_block(c, c->buf); c->n = 0; }
    }
}
static uint64_t sha_final64(Sha256 *c)
{
    uint64_t bits = c->len * 8;
    uint8_t pad = 0x80, z = 0, lb[8];
    sha_update(c, &pad, 1);
    while (c->n != 56) sha_update(c, &z, 1);
    for (int i = 0; i < 8; i++) lb[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha_update(c, lb, 8);
    return ((uint64_t)c->h[0] << 32) | c->h[1];   /* first 8 digest bytes */
}

/* Texture key and decode. Shared with the offline texture extractor so a
 * resources-folder texture extracted offline is found by the renderer:
 *   key = SHA-256("R2049TEX1" | fmt siz w h mode_s mode_t tlut | texel values
 *         [| u16 n | n palette entries])[0:8]
 *   effective image per axis: tile size when clamped ((cm & 2) || mask == 0),
 *   else the wrap period 2^mask; values as the RDP samples them (mask/mirror,
 *   odd-row ^4); texels whose TMEM word was written by no load, or by a load
 *   that wrote none of the tile rectangle ("foreign"), are value 0. */
static uint32_t coord(uint32_t s, uint32_t mask, int mir)
{
    if (mask) {
        if (mir && ((s >> mask) & 1)) s = ~s;
        s &= (1u << mask) - 1;
    }
    return s;
}

/* ---- the decoded-texture cache across frames (RdlParams.tex_cache) ----------------------------------------
 * A tile's decode (tex_decode) is a function of the tile state, the TMEM bytes it samples and which of those TMEM words the same load
 * wrote (the "own" test compares load serials only for equality, so the serials are relabelled 1, 2, ... in order of first
 * appearance). That input is the cache key, compared in full: a hit hands back the texels and texture key the decode would make. The
 * bytes keyed are a superset of the bytes sampled: the rows 0..max t of the tile from its TMEM address at its line pitch, each up to
 * its max s texel rounded to whole words (with the high half for 32-bit texels), and the palette entries. The texture's source address
 * and Rice CRC read the frame's memory, not TMEM, and are worked out on every use. Direct-mapped, one entry per slot. The entries
 * (header, key, texels) are laid end to end in one arena allocated with the cache, and the cache starts over when the arena is full:
 * long-lived entries never lie between the frames' short-lived allocations, so the heap does not fragment. A hit hands the frame the
 * entry's texels themselves (RdlTexture.rgba_shared): a frame holds the cache from its pass to rdl_frame_free, and the arena starts
 * over only when no frame holds it (a full arena takes no new entries until then). */
/* Sized from an online race of 4 pages (web/README.md "Cost"): about 600 tile lookups a frame, and with 1024 slots and 8 MB the slots
 * collided and the arena filled every few seconds (a quarter of the lookups decoded, 139 tiles a frame). The arena lies in the web build's
 * view zone (64 MB with the renderer's and the mixer's buffers): 32 MB left too little room there for a frame's blob once fragmented. */
#define TEXCACHE_SLOTS 16384
#define TEXCACHE_ARENA_BYTES ((size_t)16 << 20)
#define TEXCACHE_KEY_MAX (64 + 4096 + 2048 + 512 + 2 * 512)
typedef struct {
    uint64_t hash, tex_key;
    uint32_t len, errors;               /* key bytes; unsupported-format texels the decode reported (rdl_error) */
    uint16_t w, h;
    uint8_t *rgba;                      /* in the arena, after the key */
    uint8_t key[];
} TexCacheEntry;
struct RdlTexCache {
    pthread_mutex_t lock;
    TexCacheEntry *slot[TEXCACHE_SLOTS];
    uint8_t *arena;
    size_t used;
    int holds, full;                    /* frames sharing texels; the arena ran out of room */
    uint64_t hits, misses, resets;
};

RdlTexCache *rdl_tex_cache_new(void)
{
    RdlTexCache *k = calloc(1, sizeof *k);
    if (!k) return NULL;
    k->arena = malloc(TEXCACHE_ARENA_BYTES);
    if (!k->arena) { free(k); return NULL; }
    pthread_mutex_init(&k->lock, NULL);
    return k;
}

void rdl_tex_cache_free(RdlTexCache *k)
{
    if (!k) return;
    pthread_mutex_destroy(&k->lock);
    free(k->arena);
    free(k);
}

void rdl_tex_cache_stats(const RdlTexCache *k, uint64_t *hits, uint64_t *misses)
{
    *hits = k ? k->hits : 0;
    *misses = k ? k->misses : 0;
}

uint64_t rdl_tex_cache_resets(const RdlTexCache *k) { return k ? k->resets : 0; }

void rdl_tex_cache_hold(RdlTexCache *k)
{
    pthread_mutex_lock(&k->lock);
    if (k->full && k->holds == 0) {   /* no frame shares the texels: the arena starts over */
        memset(k->slot, 0, sizeof k->slot);
        k->used = 0;
        k->full = 0;
        k->resets++;
    }
    k->holds++;
    pthread_mutex_unlock(&k->lock);
}

void rdl_tex_cache_release(RdlTexCache *k)
{
    pthread_mutex_lock(&k->lock);
    k->holds--;
    pthread_mutex_unlock(&k->lock);
}

/* room for an entry of key_len key bytes and rgba_len texel bytes (under the lock): NULL when it would take more than a quarter of the
 * arena, or when the arena is full (it starts over at the next rdl_tex_cache_hold that no frame shares) */
static TexCacheEntry *tex_cache_room(RdlTexCache *k, uint32_t key_len, size_t rgba_len)
{
    size_t need = (sizeof(TexCacheEntry) + key_len + rgba_len + 15) & ~(size_t)15;
    if (need > TEXCACHE_ARENA_BYTES / 4) return NULL;
    if (k->used + need > TEXCACHE_ARENA_BYTES) { k->full = 1; return NULL; }
    TexCacheEntry *e = (TexCacheEntry *)(k->arena + k->used);
    k->used += need;
    e->rgba = e->key + key_len;
    return e;
}

/* span bytes of TMEM from byte `base` on, the address wrapping at mask (mask + 1 bytes, a power of two; span <= mask + 1): at most two
 * runs. Returns span. */
static uint32_t tmem_copy_wrapped(uint8_t *dst, const uint8_t *tmem, uint32_t base, uint32_t span, uint32_t mask)
{
    uint32_t first = base & mask, run = mask + 1 - first;
    if (run >= span) { memcpy(dst, tmem + first, span); return span; }
    memcpy(dst, tmem + first, run);
    memcpy(dst + run, tmem, span - run);
    return span;
}

/* The cache key's hash (its slot): 8 bytes at a time (the key is a few KB, looked up ~600 times a frame), the tail a byte at a time */
static uint64_t key_hash(const uint8_t *key, uint32_t n)
{
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    uint32_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, key + i, 8);
        h = (h ^ w) * 0xBF58476D1CE4E5B9ull;
        h ^= h >> 29;
    }
    for (; i < n; i++) h = (h ^ key[i]) * 0x100000001B3ull;
    return h ^ (h >> 31);
}

/* Whether the n bytes at a and b are the same, 8 at a time (the C library's memcmp goes a byte at a time in the web build) */
static int key_equal(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    uint32_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t x, y;
        memcpy(&x, a + i, 8);
        memcpy(&y, b + i, 8);
        if (x != y) return 0;
    }
    for (; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

/* the cache key of tile t's decode into key (TEXCACHE_KEY_MAX bytes); its length, 0 when not cacheable (more distinct loads than
 * labels) */
static uint32_t tex_cache_key(const RdlCtx *c, const RdlTileState *t, uint32_t tt, uint32_t W, uint32_t H, uint8_t *key, uint64_t *hash)
{
    uint32_t bits = 4u << t->siz;
    int use_tlut = tt != 0 && bits <= 8;
    uint32_t n = 0;
    uint32_t head[8] = { t->fmt | (t->siz << 4) | (tt << 8) | ((uint32_t)t->pal << 12), t->line | ((uint32_t)t->tmem << 16),
                         t->uls | ((uint32_t)t->ult << 16), t->lrs | ((uint32_t)t->lrt << 16),
                         t->cms | (t->cmt << 4) | (t->masks << 8) | (t->maskt << 12), W | (H << 16), 0, 0 };
    memcpy(key, head, sizeof head); n = sizeof head;
    uint32_t max_s = W - 1, max_t = H - 1;
    if (t->masks && max_s > (1u << t->masks) - 1) max_s = (1u << t->masks) - 1;
    if (t->maskt && max_t > (1u << t->maskt) - 1) max_t = (1u << t->maskt) - 1;
    uint32_t mask = (bits == 32 || use_tlut) ? 0x7FFu : 0xFFFu;
    uint32_t row = bits == 32 ? (max_s + 1) * 2 : ((max_s + 1) * bits + 7) / 8;
    row = (row + 7) & ~7u;
    uint32_t line_b = (uint32_t)t->line * 8, base = t->tmem * 8u;
    uint32_t span = max_t * line_b + row;
    if (span > mask + 1) span = mask + 1;
    n += tmem_copy_wrapped(key + n, c->tmem, base, span, mask);
    if (bits == 32) n += tmem_copy_wrapped(key + n, c->tmem + 0x800, base, span, mask);
    if (use_tlut) {
        uint32_t pfirst = bits == 4 ? 16u * t->pal : 0u, pn = bits == 4 ? 16u : 256u;
        for (uint32_t e = 0; e < pn; e++) {
            uint32_t wa = (256 + pfirst + e) * 8;
            key[n++] = c->tmem[wa & 0xFFF]; key[n++] = c->tmem[(wa + 1) & 0xFFF];
        }
    }
    uint32_t seen[64], nseen = 0;
    for (uint32_t i = 0; i < span; i += 8) {   /* the load label of every keyed word (span is whole words) */
        uint32_t s = c->tmem_word_load[((base + i) & mask) >> 3];
        uint16_t l = 0;
        if (s) {
            uint32_t j = 0;
            while (j < nseen && seen[j] != s) j++;
            if (j == nseen) { if (nseen == 64) return 0; seen[nseen++] = s; }
            l = (uint16_t)(j + 1);
        }
        key[n++] = (uint8_t)l; key[n++] = (uint8_t)(l >> 8);
    }
    *hash = key_hash(key, n);
    return n;
}

static void replay_errors(RdlCtx *c, const RdlTileState *t, uint32_t errors)
{
    if (!errors) return;
    rdl_error(c, "unsupported texel format fmt %u bits %u", t->fmt, 4u << t->siz);
    c->f->stats.errors += errors - 1;
}

/* The texels of tile t as the RDP samples them (W x H, RGBA8) and their key (below). -1: out of memory. */
static int tex_decode(RdlCtx *c, const RdlTileState *t, uint32_t tt, uint32_t W, uint32_t H, int32_t tw, int32_t th,
                      uint8_t mode_s, uint8_t mode_t, uint8_t **rgba_out, uint64_t *key_out)
{
    uint32_t bits = 4u << t->siz;
    int use_tlut = tt != 0 && bits <= 8;
    int mir_s = (t->cms & 1) && t->masks > 0, mir_t = (t->cmt & 1) && t->maskt > 0;   /* as rdl_tex_for_tile, clamped or not */
    uint32_t n = W * H;
    uint32_t *vals = malloc(n * sizeof *vals);
    uint16_t *word = malloc(n * sizeof *word);
    uint8_t *rgba = malloc((size_t)n * 4);
    if (!vals || !word || !rgba) { free(vals); free(word); free(rgba); return -1; }
    uint32_t line_b = (uint32_t)t->line * 8;
    /* loads that wrote the tile rectangle ("own") */
    uint32_t own[16]; int nown = 0;
    for (uint32_t y = 0; y < H; y++) {
        uint32_t ty = coord(y, t->maskt, mir_t);
        for (uint32_t x = 0; x < W; x++) {
            uint32_t sx = coord(x, t->masks, mir_s), v, o;
            if (bits == 32) {
                o = (t->tmem * 8u + ty * line_b + sx * 2) & 0x7FF;
                if (ty & 1) o ^= 4;
                v = ((uint32_t)c->tmem[o] << 24) | ((uint32_t)c->tmem[o + 1] << 16) |
                    ((uint32_t)c->tmem[0x800 + o] << 8) | c->tmem[0x801 + o];
            } else {
                o = t->tmem * 8u + ty * line_b + sx * bits / 8;
                if (ty & 1) o ^= 4;
                o &= use_tlut ? 0x7FF : 0xFFF;
                uint8_t b = c->tmem[o];
                if (bits == 4) v = (sx & 1) ? b & 15u : (uint32_t)(b >> 4);
                else if (bits == 8) v = b;
                else v = ((uint32_t)b << 8) | c->tmem[(o + 1) & 0xFFF];
            }
            vals[y * W + x] = v;
            word[y * W + x] = (uint16_t)(o >> 3);
            if ((int32_t)x < tw && (int32_t)y < th) {
                uint32_t s = c->tmem_word_load[o >> 3];
                int seen = 0;
                for (int k = 0; k < nown; k++) if (own[k] == s) seen = 1;
                if (!seen && s && nown < 16) own[nown++] = s;
            }
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t s = c->tmem_word_load[word[i]];
        int ok = 0;
        for (int k = 0; k < nown; k++) if (own[k] == s) ok = 1;
        if (!s || !ok) vals[i] = 0;          /* foreign / never loaded -> value 0 */
    }
    uint16_t pal16[256];
    uint32_t pfirst = bits == 4 ? 16u * t->pal : 0u, pn = bits == 4 ? 16u : 256u;
    if (use_tlut)
        for (uint32_t e = 0; e < pn; e++) {
            uint32_t wa = (256 + pfirst + e) * 8;
            pal16[e] = (uint16_t)(((uint32_t)c->tmem[wa & 0xFFF] << 8) | c->tmem[(wa + 1) & 0xFFF]);
        }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v = vals[i];
        uint8_t r = 128, g = 128, b = 128, a = 255;
        if (use_tlut) {
            uint32_t e = pal16[v < pn ? v : 0];
            if (tt == 3) { r = g = b = (uint8_t)(e >> 8); a = (uint8_t)e; }
            else { r = c5(e >> 11); g = c5(e >> 6); b = c5(e >> 1); a = (e & 1) ? 255 : 0; }
        } else if (t->fmt == 0 && bits == 32) { r = v >> 24; g = v >> 16; b = v >> 8; a = v; }
        else if (t->fmt == 0 && bits == 16) { r = c5(v >> 11); g = c5(v >> 6); b = c5(v >> 1); a = (v & 1) ? 255 : 0; }
        else if (t->fmt == 3 && bits == 16) { r = g = b = (uint8_t)(v >> 8); a = (uint8_t)v; }
        else if (t->fmt == 3 && bits == 8) { r = g = b = (uint8_t)((v >> 4) * 17); a = (uint8_t)((v & 15) * 17); }
        else if (t->fmt == 3 && bits == 4) { r = g = b = (uint8_t)((v >> 1) * 255 / 7); a = (v & 1) ? 255 : 0; }
        else if (t->fmt == 4 && bits == 4) { r = g = b = a = (uint8_t)(v * 17); }
        else if (t->fmt == 4 && bits == 8) { r = g = b = a = (uint8_t)v; }
        else rdl_error(c, "unsupported texel format fmt %u bits %u", t->fmt, bits);
        rgba[i * 4] = r; rgba[i * 4 + 1] = g; rgba[i * 4 + 2] = b; rgba[i * 4 + 3] = a;
    }
    /* key */
    Sha256 h;
    sha_init(&h);
    sha_update(&h, "R2049TEX1", 9);
    uint8_t hdr[9] = { t->fmt, t->siz, (uint8_t)(W >> 8), (uint8_t)W, (uint8_t)(H >> 8), (uint8_t)H,
                       mode_s, mode_t, (uint8_t)(use_tlut ? tt : 0) };
    sha_update(&h, hdr, 9);
    {   /* the texel values, big-endian, 1 / 2 / 4 bytes each: hashed as one run (the vals array is reused for the bytes) */
        uint32_t vb = bits <= 8 ? 1u : bits == 16 ? 2u : 4u;
        uint8_t *kb = (uint8_t *)vals;   /* byte i*vb ends at or before value i's own bytes: written in order, no value is read after it is overwritten */
        for (uint32_t i = 0; i < n; i++) {
            uint32_t v = vals[i];
            if (vb == 1) kb[i] = (uint8_t)v;
            else if (vb == 2) { kb[2 * i] = (uint8_t)(v >> 8); kb[2 * i + 1] = (uint8_t)v; }
            else { kb[4 * i] = (uint8_t)(v >> 24); kb[4 * i + 1] = (uint8_t)(v >> 16); kb[4 * i + 2] = (uint8_t)(v >> 8); kb[4 * i + 3] = (uint8_t)v; }
        }
        sha_update(&h, kb, (size_t)n * vb);
    }
    if (use_tlut) {
        uint8_t nb[2] = { (uint8_t)(pn >> 8), (uint8_t)pn };
        sha_update(&h, nb, 2);
        for (uint32_t e = 0; e < pn; e++) { uint8_t eb[2] = { (uint8_t)(pal16[e] >> 8), (uint8_t)pal16[e] }; sha_update(&h, eb, 2); }
    }
    *key_out = sha_final64(&h);
    free(vals); free(word);
    *rgba_out = rgba;
    return 0;
}

/* The memo key of tile t (its state sig, the size it samples, and the ident of the load behind each TMEM word it reads: the words
 * tex_cache_key keys, the palette's): two tiles of one key in a frame decode alike. Never 0. */
static uint64_t tile_memo_key(const RdlCtx *c, const RdlTileState *t, const uint32_t sig[5], uint32_t tt, uint32_t W, uint32_t H)
{
    uint32_t bits = 4u << t->siz;
    int use_tlut = tt != 0 && bits <= 8;
    uint64_t h = 0x5EED;
    for (int k = 0; k < 5; k++) h = mix64(h, sig[k]);
    h = mix64(h, W | (H << 16));
    uint32_t max_s = W - 1, max_t = H - 1;   /* the span tex_cache_key keys */
    if (t->masks && max_s > (1u << t->masks) - 1) max_s = (1u << t->masks) - 1;
    if (t->maskt && max_t > (1u << t->maskt) - 1) max_t = (1u << t->maskt) - 1;
    uint32_t mask = (bits == 32 || use_tlut) ? 0x7FFu : 0xFFFu;
    uint32_t row = bits == 32 ? (max_s + 1) * 2 : ((max_s + 1) * bits + 7) / 8;
    row = (row + 7) & ~7u;
    uint32_t base = t->tmem * 8u, span = max_t * (uint32_t)t->line * 8 + row;
    if (span > mask + 1) span = mask + 1;
    uint64_t prev = ~0ull;
    for (uint32_t i = 0; i < span; i += 8) {   /* the runs of words of one load: where each starts and its ident */
        uint64_t id = c->tmem_word_ident[((base + i) & mask) >> 3];
        if (id != prev) { h = mix64(mix64(h, i), id); prev = id; }
    }
    if (bits == 32) {
        prev = ~0ull;
        for (uint32_t i = 0; i < span; i += 8) {
            uint64_t id = c->tmem_word_ident[(0x800 + ((base + i) & mask)) >> 3];
            if (id != prev) { h = mix64(mix64(h, 0x10000u + i), id); prev = id; }
        }
    }
    if (use_tlut) {
        uint32_t pfirst = bits == 4 ? 16u * t->pal : 0u, pn = bits == 4 ? 16u : 256u;
        prev = ~0ull;
        for (uint32_t e = 0; e < pn; e++) {
            uint64_t id = c->tmem_word_ident[(256 + pfirst + e) & 511];
            if (id != prev) { h = mix64(mix64(h, 0x20000u + e), id); prev = id; }
        }
    }
    return h ? h : 1;
}

/* the memo's slot of key (its own, or the empty one it would take) */
static uint32_t memo_slot(const RdlCtx *c, uint64_t key)
{
    uint32_t i = (uint32_t)(key >> 40) & (RDL_TEX_MEMO - 1);
    while (c->memo_key[i] && c->memo_key[i] != key) i = (i + 1) & (RDL_TEX_MEMO - 1);
    return i;
}

int32_t rdl_tex_for_tile(RdlCtx *c, int ti)
{
    const RdlTileState *t = &c->tile[ti & 7];
    RdlFrame *f = c->f;
    uint32_t tt = (c->om_h >> 14) & 3;
    uint32_t bits = 4u << t->siz;
    int use_tlut = tt != 0 && bits <= 8;
    int32_t tw = (t->lrs >> 2) - (t->uls >> 2) + 1;
    int32_t th = (t->lrt >> 2) - (t->ult >> 2) + 1;
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    int clamp_s = (t->cms & 2) || t->masks == 0, clamp_t = (t->cmt & 2) || t->maskt == 0;
    int mir_s = (t->cms & 1) && t->masks > 0, mir_t = (t->cmt & 1) && t->maskt > 0;
    uint32_t W = clamp_s ? (uint32_t)tw : 1u << t->masks, H = clamp_t ? (uint32_t)th : 1u << t->maskt;
    if (W > 1024) W = 1024;
    if (H > 1024) H = 1024;
    uint8_t mode_s = clamp_s ? 2 : (mir_s ? 1 : 0), mode_t = clamp_t ? 2 : (mir_t ? 1 : 0);

    /* decode cache: same tile state + no load since -> same texture */
    uint32_t sig[6] = { t->fmt | (t->siz << 4) | (tt << 8) | ((uint32_t)t->pal << 12),
                        t->line | ((uint32_t)t->tmem << 16), t->uls | ((uint32_t)t->ult << 16),
                        t->lrs | ((uint32_t)t->lrt << 16),
                        t->cms | (t->cmt << 4) | (t->masks << 8) | (t->maskt << 12),
                        c->load_serial };
    f->stats.tex_lookups++;
    for (int i = 0; i < c->tcache_n; i++) {
        const uint32_t *q = c->tcache_sig[i];
        if (q[5] == sig[5] && q[0] == sig[0] && q[1] == sig[1] && q[2] == sig[2] && q[3] == sig[3] && q[4] == sig[4]) {
            f->stats.tex_state_hits++;
            if (c->tcache_idx[i] >= 0) f->textures[c->tcache_idx[i]].uses++;
            return c->tcache_idx[i];
        }
    }

    /* the frame's memo: a tile whose words the same loads wrote as an earlier tile of the same state's (the same texture loaded again for
     * another object) is that texture, without keying its texels again */
    uint64_t memo = tile_memo_key(c, t, sig, tt, W, H);
    uint32_t mslot = memo_slot(c, memo);
    if (c->memo_key[mslot]) {
        int32_t idx = c->memo_idx[mslot];
        f->stats.tex_memo_hits++;
        replay_errors(c, t, c->memo_errors[mslot]);
        f->textures[idx].uses++;
        memcpy(c->tcache_sig[c->tcache_pos], sig, sizeof sig);
        c->tcache_idx[c->tcache_pos] = idx;
        c->tcache_pos = (c->tcache_pos + 1) % 64;
        if (c->tcache_n < 64) c->tcache_n++;
        return idx;
    }
    uint32_t errors_before = f->stats.errors;

    uint8_t *rgba = NULL;
    uint64_t key = 0;
    RdlTexCache *k = c->tex_cache;
    uint8_t ckey[TEXCACHE_KEY_MAX];
    uint64_t chash = 0;
    uint32_t clen = k ? tex_cache_key(c, t, tt, W, H, ckey, &chash) : 0;
    int hit = 0;
    if (clen) {
        pthread_mutex_lock(&k->lock);
        TexCacheEntry *e = k->slot[chash % TEXCACHE_SLOTS];
        if (e && e->hash == chash && e->len == clen && key_equal(e->key, ckey, clen)) {
            rgba = e->rgba;   /* shared: the frame holds the cache (rdl_run_frame) */
            key = e->tex_key;
            replay_errors(c, t, e->errors);
            hit = 1;
            k->hits++;
            f->stats.tex_cache_hits++;
        }
        pthread_mutex_unlock(&k->lock);
    }
    if (!hit) {
        uint32_t errors0 = f->stats.errors;
        f->stats.tex_decodes++;
        if (tex_decode(c, t, tt, W, H, tw, th, mode_s, mode_t, &rgba, &key) != 0) return -1;
        if (clen) {
            pthread_mutex_lock(&k->lock);
            TexCacheEntry *e = tex_cache_room(k, clen, (size_t)W * H * 4);
            if (e) {
                memcpy(e->key, ckey, clen);
                e->len = clen; e->hash = chash; e->tex_key = key; e->w = (uint16_t)W; e->h = (uint16_t)H;
                e->errors = f->stats.errors - errors0;
                memcpy(e->rgba, rgba, (size_t)W * H * 4);
                k->slot[chash % TEXCACHE_SLOTS] = e;
                k->misses++;
            }
            pthread_mutex_unlock(&k->lock);
        }
    }
    uint32_t line_b = (uint32_t)t->line * 8;
    uint32_t pfirst = bits == 4 ? 16u * t->pal : 0u;

    int32_t idx = -1;
    uint32_t slot = (uint32_t)(key ^ (key >> 32)) & (RDL_TEX_SLOTS - 1);
    if (f->ntextures < RDL_TEX_SLOTS / 2) {   /* the index holds every texture of the frame while it is at most half full */
        for (; c->tex_slot[slot]; slot = (slot + 1) & (RDL_TEX_SLOTS - 1))
            if (f->textures[c->tex_slot[slot] - 1].key == key) { idx = c->tex_slot[slot] - 1; break; }
    } else {
        for (uint32_t i = 0; i < f->ntextures; i++)
            if (f->textures[i].key == key) { idx = (int32_t)i; break; }
    }
    if (idx >= 0) {
        if (!hit) free(rgba);
        f->textures[idx].uses++;
    } else {
        if (f->ntextures >= f->cap_textures) {
            uint32_t nc = f->cap_textures ? f->cap_textures * 2 : 64;
            RdlTexture *nt = realloc(f->textures, nc * sizeof *nt);
            if (!nt) { if (!hit) free(rgba); return -1; }
            f->textures = nt; f->cap_textures = nc;
        }
        RdlTexture *x = &f->textures[f->ntextures];
        memset(x, 0, sizeof *x);
        x->key = key; x->w = (uint16_t)W; x->h = (uint16_t)H;
        x->fmt = t->fmt; x->siz = t->siz; x->tlut_type = (uint8_t)(use_tlut ? tt : 0);
        x->mode_s = mode_s; x->mode_t = mode_t;
        x->rgba = rgba; x->rgba_shared = (uint8_t)hit; x->ok = 1; x->uses = 1;
        const RdlLoad *ld = covering_load(c, (t->tmem * 8u) & 0xFFF, 0);
        if (ld) {
            uint32_t off = t->tmem * 8u - ld->tmem_lo;
            if (ld->kind == 0) {
                x->src = (ld->src + (ld->siz == 3 ? off * 2 : off)) | RDL_KSEG0;
                if (!c->no_rice_crc)
                    x->rice_crc = rice_crc(c, x->src, (uint32_t)tw, (uint32_t)th, t->siz, t->siz == 3 ? line_b * 2 : line_b);
            } else {
                x->src = ld->src | RDL_KSEG0;
                if (!c->no_rice_crc) x->rice_crc = rice_crc(c, x->src, (uint32_t)tw, (uint32_t)th, t->siz, ld->row_bytes);
            }
        }
        if (use_tlut) {
            const RdlLoad *tl = covering_load(c, (0x800 + 8 * pfirst) & 0xFFF, 1);
            if (tl) x->tlut_src = (tl->src + (0x800 + 8 * pfirst - tl->tmem_lo) / 4) | RDL_KSEG0;
        }
        idx = (int32_t)f->ntextures++;
        if (idx < RDL_TEX_SLOTS / 2) c->tex_slot[slot] = idx + 1;   /* slot: the free one the probe above ended at */
    }
    memcpy(c->tcache_sig[c->tcache_pos], sig, sizeof sig);
    c->tcache_idx[c->tcache_pos] = idx;
    c->tcache_pos = (c->tcache_pos + 1) % 64;
    if (c->tcache_n < 64) c->tcache_n++;
    if (c->memo_n < RDL_TEX_MEMO / 2) {   /* at most half full: the probes stay short */
        c->memo_key[mslot] = memo; c->memo_idx[mslot] = idx; c->memo_errors[mslot] = f->stats.errors - errors_before;
        c->memo_n++;
    }
    return idx;
}
