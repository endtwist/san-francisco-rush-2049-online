/* Rush2049-Win/src/hle_material.c — the look's surface materials, per texture (high quality, view only).
 *
 * The game's display lists carry baked vertex colours and textures, no materials. The look needs two facts about a surface that the
 * N64 data does not state, so they are derived here from each texture's own N64 texels, once, when the texture cache first resolves
 * its key (hle_tex.c resolve), and kept on the cache entry (HleTexEntry.material):
 *   road      asphalt: wet and mirror-like at night (the look's reflections, hle_look.c POST_SSR), on surfaces facing up only
 *   emissive  lights on a dark ground (lit windows, signs) or a texture that is mostly bright saturated colour (neon tubes, light
 *             walls): its bright texels glow (the light pass lifts them into HDR, the bloom spreads them)
 * The rules are the table below (MATERIAL_RULES: measured texel statistics, then a class); the key table (MATERIAL_KEYS) overrides
 * the rules for a texture they get wrong. RUSH_LOOK_MATERIALS=1 prints every texture's statistics and class (stderr), to tune both.
 *
 * The class reaches the scene shader as HleDrawU.look.w (hle_bind_tiles, the draw's first tile): HLE_MATERIAL_* below. */
#include "hle_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the statistics of one texture's texels (colour channels 0..1; a texel with alpha below 0.5 is not counted) */
typedef struct {
    float mean;         /* mean of each texel's brightest channel */
    float spread;       /* standard deviation of it */
    float saturation;   /* mean (max - min) / max */
    float bright;       /* share of texels whose brightest channel is above 0.72 */
    float dark;         /* share below 0.28 */
    float neon;         /* share both bright (above 0.6) and saturated (above 0.5) */
    int texels;         /* texels counted */
} TexStats;

typedef enum { CLASS_PLAIN, CLASS_ROAD, CLASS_EMISSIVE } MaterialClass;

/* the rules, first match wins: a texture of at least min_texels whose statistics fall inside every range is that class, with that
 * emissive strength (0..1; road: unused) */
typedef struct {
    const char *what;
    MaterialClass cls;
    float strength;
    int min_texels;
    float mean_lo, mean_hi, spread_hi, sat_hi, bright_lo, bright_hi, dark_lo, neon_lo;
} MaterialRule;

static const MaterialRule MATERIAL_RULES[] = {
    /*  what                               class           str  texels  mean        spread sat   bright      dark  neon */
    { "neon tube / light wall",            CLASS_EMISSIVE, 1.0f, 16,  0.55f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.45f },
    { "lights on a dark ground (windows)", CLASS_EMISSIVE, 0.8f, 64,  0.0f, 0.55f, 1.0f, 1.0f, 0.04f, 0.45f, 0.35f, 0.0f },
    { "asphalt",                           CLASS_ROAD,     0.0f, 256, 0.12f, 0.60f, 0.14f, 0.18f, 0.0f, 0.02f, 0.0f, 0.0f },
};

/* texture keys whose class the rules get wrong (references/display-lists-and-textures.md keys): key, class, strength */
typedef struct { uint64_t key; MaterialClass cls; float strength; } MaterialKey;
static const MaterialKey MATERIAL_KEYS[] = {
    { 0, CLASS_PLAIN, 0 },   /* (none yet) */
};

static TexStats tex_stats(const uint8_t *rgba, int w, int h)
{
    TexStats s;
    memset(&s, 0, sizeof s);
    double sum = 0, sum2 = 0, sat = 0;
    int bright = 0, dark = 0, neon = 0;
    for (int i = 0; i < w * h; i++) {
        const uint8_t *p = rgba + (size_t)i * 4;
        if (p[3] < 128) continue;
        float r = p[0] / 255.0f, g = p[1] / 255.0f, b = p[2] / 255.0f;
        float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b));
        float st = mx > 1e-3f ? (mx - mn) / mx : 0;
        sum += mx; sum2 += (double)mx * mx; sat += st;
        bright += mx > 0.72f; dark += mx < 0.28f; neon += mx > 0.6f && st > 0.5f;
        s.texels++;
    }
    if (!s.texels) return s;
    double n = s.texels;
    s.mean = (float)(sum / n);
    s.spread = (float)sqrt(fmax(0.0, sum2 / n - (sum / n) * (sum / n)));
    s.saturation = (float)(sat / n);
    s.bright = (float)(bright / n); s.dark = (float)(dark / n); s.neon = (float)(neon / n);
    return s;
}

static int rule_matches(const MaterialRule *r, const TexStats *s)
{
    return s->texels >= r->min_texels && s->mean >= r->mean_lo && s->mean <= r->mean_hi && s->spread <= r->spread_hi &&
           s->saturation <= r->sat_hi && s->bright >= r->bright_lo && s->bright <= r->bright_hi && s->dark >= r->dark_lo &&
           s->neon >= r->neon_lo;
}

static float encode(MaterialClass cls, float strength)
{
    if (cls == CLASS_ROAD) return HLE_MATERIAL_ROAD;
    if (cls == CLASS_EMISSIVE) return HLE_MATERIAL_EMISSIVE + fminf(fmaxf(strength, 0.0f), 1.0f);
    return HLE_MATERIAL_PLAIN;
}

float hle_material_classify(uint64_t key, const uint8_t *rgba, int w, int h)
{
    static int trace = -1;
    if (trace < 0) { const char *e = getenv("RUSH_LOOK_MATERIALS"); trace = e && strcmp(e, "1") == 0; }
    for (size_t k = 0; k < sizeof MATERIAL_KEYS / sizeof MATERIAL_KEYS[0]; k++)
        if (MATERIAL_KEYS[k].key && MATERIAL_KEYS[k].key == key) return encode(MATERIAL_KEYS[k].cls, MATERIAL_KEYS[k].strength);
    if (!rgba || w <= 0 || h <= 0) return HLE_MATERIAL_PLAIN;
    static int texdump = -1;   /* RUSH_LOOK_DUMP_ALL=1 (dev, tools/rebuild/): each texture's texels once, as hex RGBA */
    if (texdump < 0) { const char *e = getenv("RUSH_LOOK_DUMP_ALL"); texdump = e && *e == '1'; }
    if (texdump && w * h <= 128 * 128) {
        fprintf(stderr, "[texel] %llx %d %d ", (unsigned long long)key, w, h);
        for (int i = 0; i < w * h * 4; i++) fprintf(stderr, "%02x", rgba[i]);
        fprintf(stderr, "\n");
    }
    TexStats s = tex_stats(rgba, w, h);
    const MaterialRule *hit = NULL;
    for (size_t k = 0; k < sizeof MATERIAL_RULES / sizeof MATERIAL_RULES[0] && !hit; k++)
        if (rule_matches(&MATERIAL_RULES[k], &s)) hit = &MATERIAL_RULES[k];
    if (trace)
        fprintf(stderr, "[material] %016llx %dx%d mean %.2f spread %.2f sat %.2f bright %.2f dark %.2f neon %.2f -> %s\n",
                (unsigned long long)key, w, h, s.mean, s.spread, s.saturation, s.bright, s.dark, s.neon, hit ? hit->what : "plain");
    return hit ? encode(hit->cls, hit->strength) : HLE_MATERIAL_PLAIN;
}
