/* render2/src/r2_ktx2.c — block-compressed textures from KTX2 files (tools/render2/bcn.py writes them): BC1, BC3, BC4, BC5 with their
 * mips. Where the device has texture-compression-bc the blocks go to the GPU as they are; where it has not, each level is decoded
 * here to RGBA8 (the same texels, four to eight times the memory). Supercompressed files (zlib) are inflated by the platform's fetch
 * before they reach this (render2/web/r2_library.js): here the levels are plain. */
#include "r2_internal.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    WGPUTextureFormat format, srgbFormat;
    int blockBytes, channels;   /* channels: 1 BC4, 2 BC5, 3 BC1, 4 BC3 */
} BcInfo;

static int bc_info(uint32_t vk, BcInfo *o)
{
    switch (vk) {
    case 133: case 134: *o = (BcInfo){ WGPUTextureFormat_BC1RGBAUnorm, WGPUTextureFormat_BC1RGBAUnormSrgb, 8, 3 }; return 1;
    case 137: case 138: *o = (BcInfo){ WGPUTextureFormat_BC3RGBAUnorm, WGPUTextureFormat_BC3RGBAUnormSrgb, 16, 4 }; return 1;
    case 139: *o = (BcInfo){ WGPUTextureFormat_BC4RUnorm, WGPUTextureFormat_BC4RUnorm, 8, 1 }; return 1;
    case 141: *o = (BcInfo){ WGPUTextureFormat_BC5RGUnorm, WGPUTextureFormat_BC5RGUnorm, 16, 2 }; return 1;
    default: return 0;
    }
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

int r2_is_ktx2(const char *name)
{
    size_t n = name ? strlen(name) : 0;
    return n > 5 && strcmp(name + n - 5, ".ktx2") == 0;
}

/* ---------------------------------------------------------------- the CPU decoders (the fallback) */

static void bc1_block(const uint8_t *b, uint8_t out[16][4], int fourColour)
{
    uint32_t c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
    uint8_t pal[4][4];
    for (int k = 0; k < 2; k++) {
        uint32_t c = k ? c1 : c0;
        uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, bl = c & 31;
        pal[k][0] = (uint8_t)(r << 3 | r >> 2); pal[k][1] = (uint8_t)(g << 2 | g >> 4); pal[k][2] = (uint8_t)(bl << 3 | bl >> 2); pal[k][3] = 255;
    }
    for (int ch = 0; ch < 3; ch++) {
        if (fourColour || c0 > c1) {
            pal[2][ch] = (uint8_t)((2 * pal[0][ch] + pal[1][ch]) / 3);
            pal[3][ch] = (uint8_t)((pal[0][ch] + 2 * pal[1][ch]) / 3);
        } else {
            pal[2][ch] = (uint8_t)((pal[0][ch] + pal[1][ch]) / 2);
            pal[3][ch] = 0;
        }
    }
    pal[2][3] = 255;
    pal[3][3] = (fourColour || c0 > c1) ? 255 : 0;
    uint32_t bits = rd32(b + 4);
    for (int i = 0; i < 16; i++) memcpy(out[i], pal[(bits >> (2 * i)) & 3], 4);
}

static void bc4_block(const uint8_t *b, uint8_t out[16][4], int ch)
{
    int a0 = b[0], a1 = b[1];
    int pal[8] = { a0, a1 };
    if (a0 > a1) for (int k = 1; k < 7; k++) pal[k + 1] = ((7 - k) * a0 + k * a1 + 3) / 7;
    else { for (int k = 1; k < 5; k++) pal[k + 1] = ((5 - k) * a0 + k * a1 + 2) / 5; pal[6] = 0; pal[7] = 255; }
    uint64_t bits = 0;
    for (int k = 0; k < 6; k++) bits |= (uint64_t)b[2 + k] << (8 * k);
    for (int i = 0; i < 16; i++) out[i][ch] = (uint8_t)pal[(bits >> (3 * i)) & 7];
}

/* one level -> RGBA8 (w x h, malloc'd) */
static uint8_t *decode_level(const uint8_t *data, const BcInfo *bc, int w, int h)
{
    uint8_t *px = malloc((size_t)w * h * 4);
    if (!px) return NULL;
    int bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            const uint8_t *b = data + ((size_t)by * bw + bx) * bc->blockBytes;
            uint8_t t[16][4];
            for (int i = 0; i < 16; i++) { t[i][0] = t[i][1] = t[i][2] = 0; t[i][3] = 255; }
            switch (bc->channels) {
            case 3: bc1_block(b, t, 0); break;
            case 4: bc1_block(b + 8, t, 1); bc4_block(b, t, 3); break;
            case 1: bc4_block(b, t, 0); for (int i = 0; i < 16; i++) t[i][1] = t[i][2] = t[i][0]; break;
            case 2: bc4_block(b, t, 0); bc4_block(b + 8, t, 1); break;
            }
            for (int i = 0; i < 16; i++) {
                int x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                if (x < w && y < h) memcpy(px + ((size_t)y * w + x) * 4, t[i], 4);
            }
        }
    return px;
}

/* ---------------------------------------------------------------- the texture */

int r2_ktx2_texture(R2Renderer *r, const uint8_t *bytes, size_t length, int srgb, const char *label, R2Texture2 *out)
{
    static const uint8_t id[12] = { 0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n' };
    if (!bytes || length < 80 || memcmp(bytes, id, 12)) { R2_LOG("%s: not a KTX2 file", label); return 0; }
    uint32_t vk = rd32(bytes + 12), w = rd32(bytes + 20), h = rd32(bytes + 24), levels = rd32(bytes + 40), scheme = rd32(bytes + 44);
    BcInfo bc;
    if (!bc_info(vk, &bc)) { R2_LOG("%s: KTX2 format %u not supported", label, vk); return 0; }
    if (scheme != 0) { R2_LOG("%s: KTX2 still supercompressed (%u): the platform inflates it", label, scheme); return 0; }
    if (levels < 1) levels = 1;
    if (80 + (size_t)levels * 24 > length) return 0;
    const uint8_t *index = bytes + 80;
    for (uint32_t i = 0; i < levels; i++)
        if (rd64(index + i * 24) + rd64(index + i * 24 + 8) > length) { R2_LOG("%s: KTX2 level %u out of the file", label, i); return 0; }
    int native = wgpuDeviceHasFeature(r->device, WGPUFeatureName_TextureCompressionBC) && w % 4 == 0 && h % 4 == 0;
    if (native) {
        *out = r2_texture(r->device, label, (int)w, (int)h, 1, (int)levels, srgb ? bc.srgbFormat : bc.format,
                          WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst, WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
        for (uint32_t i = 0; i < levels; i++) {
            uint32_t lw = w >> i ? w >> i : 1, lh = h >> i ? h >> i : 1;
            uint32_t bw = (lw + 3) / 4, bh = (lh + 3) / 4;
            WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
            dst.texture = out->texture;
            dst.mipLevel = i;
            WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
            layout.bytesPerRow = bw * (uint32_t)bc.blockBytes;
            layout.rowsPerImage = bh;
            WGPUExtent3D size = { bw * 4, bh * 4, 1 };
            wgpuQueueWriteTexture(r->queue, &dst, bytes + rd64(index + i * 24), (size_t)bw * bh * bc.blockBytes, &layout, &size);
        }
        return 1;
    }
    /* no BC on this device: level 0 decoded, its mips made on the GPU */
    uint8_t *px = decode_level(bytes + rd64(index), &bc, (int)w, (int)h);
    if (!px) return 0;
    int mips = r2_mip_count((int)w, (int)h);
    *out = r2_texture(r->device, label, (int)w, (int)h, 1, mips, srgb ? WGPUTextureFormat_RGBA8UnormSrgb : WGPUTextureFormat_RGBA8Unorm,
                      WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_RenderAttachment,
                      WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = out->texture;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = w * 4;
    layout.rowsPerImage = h;
    WGPUExtent3D size = { w, h, 1 };
    wgpuQueueWriteTexture(r->queue, &dst, px, (size_t)w * h * 4, &layout, &size);
    free(px);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
    r2_generate_mips(r, enc, out->texture, out->format, (int)w, (int)h, mips, 0);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuQueueSubmit(r->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    wgpuCommandEncoderRelease(enc);
    return 1;
}
