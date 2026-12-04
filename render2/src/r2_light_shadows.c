/* render2/src/r2_light_shadows.c — the punctual lights' shadows, baked once the scene has loaded: the lights and the world are static,
 * so each light's view of the world's depth is rendered once, a 90-degree face per cube direction it shines into (a spot only the
 * faces its cone reaches), into tiles of one depth atlas (R2_LIGHT_ATLAS square, R2_LIGHT_TILE per face). light_shadow.wgsl reads
 * them for the surfaces' direct light and the fog's light shafts. Cycles shadows every light; without this the shops' and lamps'
 * light passes through the walls. The cars are not in it (they move): their shadows are the moon's cascades and the AO. */
#include "r2_internal.h"
#include "r2_math.h"

#include <stdlib.h>
#include <string.h>

typedef struct { float viewProj[16]; float tile[4]; } LightFace;   /* = light_shadow.wgsl LightFace */

static const float FACE_DIRECTIONS[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
static const float FACE_UPS[6][3] = { { 0, 1, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 1 }, { 0, 1, 0 }, { 0, 1, 0 } };

/* a standard (not reversed) perspective: depth 0 at near, 1 at far */
static void perspective(float fovY, float nearZ, float farZ, float out[16])
{
    float f = 1.0f / tanf(fovY * 0.5f);
    memset(out, 0, 16 * sizeof(float));
    out[0] = f; out[5] = f;
    out[10] = farZ / (nearZ - farZ);
    out[11] = -1;
    out[14] = nearZ * farZ / (nearZ - farZ);
}

/* does a spot's cone (axis, half angle) reach into a face's 90-degree frustum? (a face's frustum spans 54.7 degrees from its axis
 * to its corners) */
static int face_reached(const R2GpuLight *l, int face)
{
    if (l->kind == 0) return 1;
    float cosOuter = l->kind == 2 ? 0.0f : -l->spotOffset / l->spotScale;
    float outer = acosf(fmaxf(-1.0f, fminf(1.0f, cosOuter)));
    float angle = acosf(fmaxf(-1.0f, fminf(1.0f, v3_dot(l->direction, FACE_DIRECTIONS[face]))));
    return angle < outer + 0.9553f;
}

void r2_light_shadows_bake(R2Renderer *r)
{
    double t0 = r2_platform_time_ms();
    const int perRow = R2_LIGHT_ATLAS / R2_LIGHT_TILE, capacity = perRow * perRow;
    r2_texture_free(&r->lightAtlas);
    r->lightAtlas = r2_texture(r->device, "light shadows", R2_LIGHT_ATLAS, R2_LIGHT_ATLAS, 1, 1, WGPUTextureFormat_Depth32Float,
                               WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment, WGPUTextureDimension_2D,
                               WGPUTextureViewDimension_2D);
    LightFace *faces = calloc((size_t)r->nlights * 6 + 1, sizeof(LightFace));
    if (!faces) return;
    int tiles = 0, shadowed = 0;
    for (int i = 0; i < r->nlights; i++) {
        R2GpuLight *l = &r->lights[i];
        int any = 0;
        for (int f = 0; f < 6; f++) {
            LightFace *lf = &faces[i * 6 + f];
            lf->tile[0] = -1;
            if (!face_reached(l, f) || tiles >= capacity) continue;
            float view[16], proj[16];
            m4_look(l->position, FACE_DIRECTIONS[f], FACE_UPS[f], view);
            perspective(3.14159265f * 0.5f, 0.05f, fmaxf(l->range, 1.0f), proj);
            m4_mul(proj, view, lf->viewProj);
            lf->tile[0] = (float)(tiles % perRow);
            lf->tile[1] = (float)(tiles / perRow);
            lf->tile[2] = (float)R2_LIGHT_TILE / (float)R2_LIGHT_ATLAS;
            wgpuQueueWriteBuffer(r->queue, r->shadowPassUniforms, (uint64_t)(R2_CASCADES + tiles) * 256, lf->viewProj, 64);
            tiles++;
            any = 1;
        }
        l->pad0 = any ? 1.0f : 0.0f;
        shadowed += any;
    }
    wgpuQueueWriteBuffer(r->queue, r->lightFaces, 0, faces, sizeof(LightFace) * (size_t)r->nlights * 6);
    wgpuQueueWriteBuffer(r->queue, r->lightBuffer, 0, r->lights, sizeof(R2GpuLight) * (size_t)r->nlights);
    r2_passes_bind(r);   /* the frame groups: the new atlas */
    /* the faces: one render pass, a viewport per tile */
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
    WGPURenderPassDepthStencilAttachment da = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    da.view = r->lightAtlas.view;
    da.depthLoadOp = WGPULoadOp_Clear;
    da.depthStoreOp = WGPUStoreOp_Store;
    da.depthClearValue = 1.0f;
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.depthStencilAttachment = &da;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, r->frameGroupShadow, 0, NULL);
    int slot = 0;
    for (int i = 0; i < r->nlights; i++)
        for (int f = 0; f < 6; f++) {
            const LightFace *lf = &faces[i * 6 + f];
            if (lf->tile[0] < 0) continue;
            float x = lf->tile[0] * R2_LIGHT_TILE, y = lf->tile[1] * R2_LIGHT_TILE;
            wgpuRenderPassEncoderSetViewport(pass, x, y, R2_LIGHT_TILE, R2_LIGHT_TILE, 0, 1);
            wgpuRenderPassEncoderSetScissorRect(pass, (uint32_t)x, (uint32_t)y, R2_LIGHT_TILE, R2_LIGHT_TILE);
            uint32_t offset = (uint32_t)((R2_CASCADES + slot) * 256);
            wgpuRenderPassEncoderSetBindGroup(pass, 2, r->shadowPassGroup, 1, &offset);
            r2_draw_model(r, pass, &r->world, 0, lf->viewProj, 0);
            slot++;
        }
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuQueueSubmit(r->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    wgpuCommandEncoderRelease(enc);
    free(faces);
    r->lightShadowsBaked = 1;
    R2_LOG("light shadows: %d of %d lights, %d faces of %d px baked in %.0f ms (CPU)", shadowed, r->nlights, tiles, R2_LIGHT_TILE,
           r2_platform_time_ms() - t0);
}
