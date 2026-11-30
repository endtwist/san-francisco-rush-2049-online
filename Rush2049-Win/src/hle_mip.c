/* Rush2049-Win/src/hle_mip.c — mip chains built on the CPU for the high-quality setting (port of
 * Rush2049-Mac/Sources/RenderHLE/RHLEMipChain.swift).
 *
 * Each level is a 2x2 box of the level above. Colour is weighted by alpha, so the transparent texels round a cut-out (whose
 * colour is arbitrary, often black) do not darken its edge at a distance. When the image's alpha is a cut-out mask (almost every
 * texel fully clear or fully opaque: foliage, fences, signs), each level's alpha is scaled so that the share of texels at or above
 * the 0.5 alpha-test threshold stays that of level 0: averaged alpha alone falls below the threshold as the level shrinks and
 * distant cut-outs thin out and vanish. */
#include "hle_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* a cut-out mask: some texels below the 0.5 threshold, and at most 5% of all texels partly transparent */
static int is_cutout_mask(const unsigned char *rgba, int n)
{
    int below = 0, partial = 0;
    for (int i = 0; i < n; i++) {
        unsigned a = rgba[i * 4 + 3];
        if (a < 128) below++;
        if (a > 8 && a < 247) partial++;
    }
    return below > 0 && partial * 20 <= n;
}

/* the share of texels whose alpha, times scale, passes the 0.5 alpha test */
static float alpha_test_coverage(const unsigned char *rgba, int n, float scale)
{
    if (n <= 0) return 0;
    int pass = 0;
    for (int i = 0; i < n; i++) if ((float)rgba[i * 4 + 3] * scale >= 127.5f) pass++;
    return (float)pass / (float)n;
}

/* raise the level's alpha so its alpha-test coverage comes closest to target (bisection on the scale). Never below the box
 * average (scale >= 1): a mostly opaque texture's few clear texels average to 0.75 one level down, coverage rises above level 0's,
 * and a scale below 1 then pushed some of them under the threshold: new holes, dark specks on the road */
static void preserve_coverage(unsigned char *rgba, int n, float target)
{
    float lo = 1.0f, hi = 8.0f;
    if (alpha_test_coverage(rgba, n, 1.0f) >= target) return;
    for (int k = 0; k < 12; k++) {
        float mid = (lo + hi) / 2;
        if (alpha_test_coverage(rgba, n, mid) < target) lo = mid; else hi = mid;
    }
    for (int i = 0; i < n; i++) {
        float a = roundf((float)rgba[i * 4 + 3] * hi);
        rgba[i * 4 + 3] = (unsigned char)(a > 255 ? 255 : a);
    }
}

/* alpha-weighted 2x2 box of src (sw x sh) into dst (max(1, sw/2) x max(1, sh/2)); an odd last row / column is folded in */
static void box_halve(const unsigned char *src, int sw, int sh, unsigned char *dst)
{
    int nw = sw / 2 > 0 ? sw / 2 : 1, nh = sh / 2 > 0 ? sh / 2 : 1;
    for (int y = 0; y < nh; y++) {
        int y0 = 2 * y < sh - 1 ? 2 * y : sh - 1, y1 = 2 * y + 1 < sh - 1 ? 2 * y + 1 : sh - 1;
        for (int x = 0; x < nw; x++) {
            int x0 = 2 * x < sw - 1 ? 2 * x : sw - 1, x1 = 2 * x + 1 < sw - 1 ? 2 * x + 1 : sw - 1;
            const int at[4] = { (y0 * sw + x0) * 4, (y0 * sw + x1) * 4, (y1 * sw + x0) * 4, (y1 * sw + x1) * 4 };
            int r = 0, g = 0, b = 0, a = 0, rp = 0, gp = 0, bp = 0;
            for (int k = 0; k < 4; k++) {
                const unsigned char *p = src + at[k];
                r += p[0]; g += p[1]; b += p[2]; a += p[3];
                rp += p[0] * p[3]; gp += p[1] * p[3]; bp += p[2] * p[3];
            }
            unsigned char *o = dst + (y * nw + x) * 4;
            if (a > 0) {
                o[0] = (unsigned char)((rp + a / 2) / a); o[1] = (unsigned char)((gp + a / 2) / a); o[2] = (unsigned char)((bp + a / 2) / a);
            } else {
                o[0] = (unsigned char)((r + 2) / 4); o[1] = (unsigned char)((g + 2) / 4); o[2] = (unsigned char)((b + 2) / 4);
            }
            o[3] = (unsigned char)((a + 2) / 4);
        }
    }
}

int hle_mip_chain(const unsigned char *rgba, int w, int h, HleMipChain *out)
{
    memset(out, 0, sizeof *out);
    if (!rgba || w <= 0 || h <= 0) return -1;
    size_t total = 0;
    int levels = 0;
    for (int lw = w, lh = h;; lw = lw / 2 > 0 ? lw / 2 : 1, lh = lh / 2 > 0 ? lh / 2 : 1) {
        total += (size_t)lw * (size_t)lh * 4;
        levels++;
        if ((lw == 1 && lh == 1) || levels == HLE_MIP_MAX_LEVELS) break;
    }
    out->data = malloc(total);
    if (!out->data) return -1;
    memcpy(out->data, rgba, (size_t)w * (size_t)h * 4);
    int cutout = is_cutout_mask(rgba, w * h);
    float coverage0 = cutout ? alpha_test_coverage(rgba, w * h, 1.0f) : 0;
    size_t off = 0;
    int lw = w, lh = h;
    for (int k = 0; k < levels; k++) {
        out->w[k] = lw; out->h[k] = lh; out->offset[k] = off;
        if (k + 1 < levels) {
            unsigned char *dst = out->data + off + (size_t)lw * (size_t)lh * 4;
            box_halve(out->data + off, lw, lh, dst);
            off += (size_t)lw * (size_t)lh * 4;
            lw = lw / 2 > 0 ? lw / 2 : 1;
            lh = lh / 2 > 0 ? lh / 2 : 1;
            if (cutout) preserve_coverage(dst, lw * lh, coverage0);
        }
    }
    out->levels = levels;
    return 0;
}

void hle_mip_chain_free(HleMipChain *c)
{
    free(c->data);
    memset(c, 0, sizeof *c);
}
