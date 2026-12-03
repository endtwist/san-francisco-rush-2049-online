/* render2/src/r2_graph.c — the frame graph: named transient targets and the passes that read and write them.
 *
 * Each pass declares the resources it reads (sampled or storage) and writes (storage or attachment); the graph derives every
 * target's usage from those declarations, allocates the targets at the output's size (or a share of it, or a fixed size), checks
 * that each read has a writer earlier in the frame (or is history: last frame's), and runs the passes in their declared order,
 * each between two timestamp queries when the device has them (the per-pass GPU times: render2_pass_times). */
#include "r2_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int r2_graph_resource(R2Graph *g, const char *name, WGPUTextureFormat f, float scale, int w, int h, int depth, int mips,
                      WGPUTextureDimension dim, WGPUTextureViewDimension viewDim)
{
    if (g->nresources >= R2_MAX_RESOURCES) return -1;
    R2Resource *res = &g->resources[g->nresources];
    memset(res, 0, sizeof *res);
    snprintf(res->name, sizeof res->name, "%s", name);
    res->format = f; res->scale = scale; res->width = w; res->height = h; res->depth = depth > 0 ? depth : 1; res->mips = mips > 0 ? mips : 1;
    res->dimension = dim; res->viewDimension = viewDim;
    return g->nresources++;
}

int r2_graph_pass(R2Graph *g, const char *name, R2PassRun run, const int *reads, int nreads, const int *writes, const int *accesses, int nwrites)
{
    if (g->npasses >= R2_MAX_PASSES) return -1;
    R2Pass *p = &g->passes[g->npasses];
    memset(p, 0, sizeof *p);
    snprintf(p->name, sizeof p->name, "%s", name);
    p->run = run;
    p->enabled = 1;
    for (int i = 0; i < nreads && i < 8; i++) {
        p->reads[p->nreads++] = reads[i];
        R2Resource *res = &g->resources[reads[i]];
        res->usage |= WGPUTextureUsage_TextureBinding;
    }
    for (int i = 0; i < nwrites && i < 8; i++) {
        p->writes[p->nwrites++] = writes[i];
        R2Resource *res = &g->resources[writes[i]];
        if (accesses[i] & R2_WRITE_STORAGE) res->usage |= WGPUTextureUsage_StorageBinding;
        if (accesses[i] & R2_WRITE_ATTACHMENT) res->usage |= WGPUTextureUsage_RenderAttachment;
        if (accesses[i] & R2_READ_SAMPLED) res->usage |= WGPUTextureUsage_TextureBinding;
    }
    return g->npasses++;
}

void r2_graph_declare_read(R2Graph *g, int resource, int access)
{
    R2Resource *res = &g->resources[resource];
    if (access & R2_READ_SAMPLED) res->usage |= WGPUTextureUsage_TextureBinding;
    if (access & (R2_READ_STORAGE | R2_WRITE_STORAGE)) res->usage |= WGPUTextureUsage_StorageBinding;
}

/* every read must follow a write of the same frame, or be a history resource */
static void validate(R2Graph *g)
{
    int written[R2_MAX_RESOURCES] = { 0 };
    for (int p = 0; p < g->npasses; p++) {
        const R2Pass *pass = &g->passes[p];
        for (int i = 0; i < pass->nreads; i++) {
            const R2Resource *res = &g->resources[pass->reads[i]];
            if (!written[pass->reads[i]] && !res->history)
                R2_LOG("frame graph: pass %s reads %s before any pass writes it", pass->name, res->name);
        }
        for (int i = 0; i < pass->nwrites; i++) written[pass->writes[i]] = 1;
    }
}

int r2_graph_allocate(R2Renderer *r, R2Graph *g, int width, int height)
{
    if (g->allocated && g->width == width && g->height == height) return 0;
    if (!g->allocated) validate(g);
    for (int i = 0; i < g->nresources; i++) {
        R2Resource *res = &g->resources[i];
        r2_texture_free(&res->tex);
        int w = res->scale > 0 ? (int)((float)width * res->scale + 0.5f) : res->width;
        int h = res->scale > 0 ? (int)((float)height * res->scale + 0.5f) : res->height;
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        int mips = res->mips;
        if (mips > r2_mip_count(w, h)) mips = r2_mip_count(w, h);
        res->tex = r2_texture(r->device, res->name, w, h, res->depth, mips, res->format, res->usage | WGPUTextureUsage_CopySrc,
                              res->dimension, res->viewDimension);
    }
    g->width = width; g->height = height;
    if (!g->queries && r->timestamps) {
        WGPUQuerySetDescriptor qd = WGPU_QUERY_SET_DESCRIPTOR_INIT;
        qd.type = WGPUQueryType_Timestamp;
        qd.count = 2 * R2_MAX_PASSES;
        g->queries = wgpuDeviceCreateQuerySet(r->device, &qd);
        g->queryResolve = r2_buffer(r->device, "timestamps", 8 * 2 * R2_MAX_PASSES, WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
        g->queryRead = r2_buffer(r->device, "timestamps read", 8 * 2 * R2_MAX_PASSES, WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    }
    g->allocated = 1;
    return 1;
}

void r2_graph_execute(R2Renderer *r, R2Graph *g, WGPUCommandEncoder enc)
{
    int timing = g->queries && !g->queryMapping;
    for (int p = 0; p < g->npasses; p++) {
        R2Pass *pass = &g->passes[p];
        if (!pass->enabled || !pass->run) continue;
        WGPUPassTimestampWrites ts = WGPU_PASS_TIMESTAMP_WRITES_INIT;
        ts.querySet = g->queries;
        ts.beginningOfPassWriteIndex = (uint32_t)(2 * p);
        ts.endOfPassWriteIndex = (uint32_t)(2 * p + 1);
        R2PassContext c = { enc, timing ? &ts : NULL };
        pass->run(r, &c);
    }
    if (timing) {
        wgpuCommandEncoderResolveQuerySet(enc, g->queries, 0, (uint32_t)(2 * g->npasses), g->queryResolve, 0);
        wgpuCommandEncoderCopyBufferToBuffer(enc, g->queryResolve, 0, g->queryRead, 0, (uint64_t)(8 * 2 * g->npasses));
    }
}

static void timestamps_mapped(WGPUMapAsyncStatus status, WGPUStringView message, void *user1, void *user2)
{
    R2Graph *g = user1;
    (void)message; (void)user2;
    if (status == WGPUMapAsyncStatus_Success) {
        const uint64_t *t = wgpuBufferGetConstMappedRange(g->queryRead, 0, (size_t)(8 * 2 * g->npasses));
        for (int p = 0; t && p < g->npasses; p++) {
            double ms = t[2 * p + 1] > t[2 * p] ? (double)(t[2 * p + 1] - t[2 * p]) / 1e6 : 0;
            if (ms > 1000) ms = 0;   /* a pass that did not run this frame */
            g->passMs[p] = g->measured ? g->passMs[p] * 0.9 + ms * 0.1 : ms;
        }
        g->measured = 1;
        wgpuBufferUnmap(g->queryRead);
    }
    g->queryMapping = 0;
}

void r2_graph_after_submit(R2Renderer *r, R2Graph *g)
{
    (void)r;
    if (!g->queries || g->queryMapping) return;
    g->queryMapping = 1;
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowSpontaneous;
    cb.callback = timestamps_mapped;
    cb.userdata1 = g;
    wgpuBufferMapAsync(g->queryRead, WGPUMapMode_Read, 0, (size_t)(8 * 2 * g->npasses), cb);
}

void r2_graph_free(R2Graph *g)
{
    for (int i = 0; i < g->nresources; i++) r2_texture_free(&g->resources[i].tex);
    if (g->queries) wgpuQuerySetRelease(g->queries);
    if (g->queryResolve) wgpuBufferRelease(g->queryResolve);
    if (g->queryRead) wgpuBufferRelease(g->queryRead);
    memset(g, 0, sizeof *g);
}
