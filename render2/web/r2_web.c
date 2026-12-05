/* render2/web/r2_web.c — render2 as its own WebAssembly module in the page: the canvas surface, and the calls the page makes (the
 * review viewer, render2/web/viewer.html, and the game page's bridge, render2/web/r2_game.js). The device comes from the page
 * (Module.preinitializedWebGPUDevice: the page asks for the features render2 uses and falls back to the game's renderer without it). */
#include "../include/render2.h"

double r2_texture_bytes_total(void);   /* r2_gpu.c */

#include <emscripten/emscripten.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <webgpu/webgpu.h>

static WGPUInstance g_instance;
static WGPUDevice g_device;
static WGPUSurface g_surface;
static WGPUTextureFormat g_format;
static R2Renderer *g_renderer;
static int g_width, g_height;
static char g_times[2048];

static void configure(int w, int h)
{
    WGPUSurfaceConfiguration c = WGPU_SURFACE_CONFIGURATION_INIT;
    c.device = g_device;
    c.format = g_format;
    c.usage = WGPUTextureUsage_RenderAttachment;
    c.width = (uint32_t)w;
    c.height = (uint32_t)h;
    c.alphaMode = WGPUCompositeAlphaMode_Opaque;
    c.presentMode = WGPUPresentMode_Fifo;
    wgpuSurfaceConfigure(g_surface, &c);
    g_width = w; g_height = h;
}

/* format: the page's navigator.gpu.getPreferredCanvasFormat(): 0 bgra8unorm, 1 rgba8unorm */
EMSCRIPTEN_KEEPALIVE int r2web_init(const char *canvasSelector, int width, int height, int format)
{
    g_instance = wgpuCreateInstance(NULL);
    g_device = emscripten_webgpu_get_device();
    if (!g_instance || !g_device) return 0;
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector canvas = WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
    canvas.selector = (WGPUStringView){ canvasSelector, strlen(canvasSelector) };
    WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
    sd.nextInChain = &canvas.chain;
    g_surface = wgpuInstanceCreateSurface(g_instance, &sd);
    g_format = format == 1 ? WGPUTextureFormat_RGBA8Unorm : WGPUTextureFormat_BGRA8Unorm;
    configure(width, height);
    R2Output out = { width, height, g_format };
    g_renderer = render2_create(g_instance, g_device, &out);
    return g_renderer != NULL;
}

EMSCRIPTEN_KEEPALIVE void r2web_load(const char *folder) { render2_load_scene(g_renderer, folder); }
EMSCRIPTEN_KEEPALIVE float r2web_progress(void) { return render2_load_progress(g_renderer); }
EMSCRIPTEN_KEEPALIVE int r2web_ready(void) { render2_pump(g_renderer); return render2_ready(g_renderer); }
EMSCRIPTEN_KEEPALIVE int r2web_set(const char *name, float value) { return render2_set(g_renderer, name, value); }
EMSCRIPTEN_KEEPALIVE float r2web_get(const char *name) { return render2_get(g_renderer, name); }
EMSCRIPTEN_KEEPALIVE void r2web_debug(int view) { render2_debug_view(g_renderer, view); }
EMSCRIPTEN_KEEPALIVE int r2web_car_model(const char *path) { return render2_car_model(g_renderer, path); }
EMSCRIPTEN_KEEPALIVE int r2web_car_ready(int model) { return render2_car_ready(g_renderer, model); }

EMSCRIPTEN_KEEPALIVE void r2web_resize(int w, int h)
{
    if (w == g_width && h == g_height) return;
    configure(w, h);
    render2_resize(g_renderer, w, h);
}

/* cars: count records of 33 floats (model index, world[16], three paint rgb, brake, headlights, boost, unused, mesh index (model -1), tint rgb) */
EMSCRIPTEN_KEEPALIVE void r2web_cars(const float *records, int count)
{
    R2Car cars[R2_MAX_CARS];
    if (count > R2_MAX_CARS) count = R2_MAX_CARS;
    for (int i = 0; i < count; i++) {
        const float *q = records + i * 33;
        cars[i].model = (int)q[0];
        memcpy(cars[i].world, q + 1, sizeof cars[i].world);
        memcpy(cars[i].paints, q + 17, sizeof cars[i].paints);
        cars[i].brake = q[26]; cars[i].headlights = q[27]; cars[i].boost = q[28]; cars[i].mesh = (int)q[29]; memcpy(cars[i].tint, q + 30, sizeof cars[i].tint);
    }
    render2_set_cars(g_renderer, cars, count);
}

/* a mesh blob (render2.h render2_mesh) at blob: its index, -1 on failure */
EMSCRIPTEN_KEEPALIVE int r2web_mesh(const uint8_t *blob, int length, int kind) { return render2_mesh(g_renderer, blob, (size_t)length, kind); }
EMSCRIPTEN_KEEPALIVE int r2web_mesh_replace(int id, const uint8_t *blob, int length, int kind) { return render2_mesh_replace(g_renderer, id, blob, (size_t)length, kind); }

/* parts: count records of 17 floats (mesh index, world[16]) */
EMSCRIPTEN_KEEPALIVE void r2web_parts(const float *records, int count)
{
    R2Part parts[R2_MAX_PARTS];
    if (count > R2_MAX_PARTS) count = R2_MAX_PARTS;
    for (int i = 0; i < count; i++) {
        parts[i].mesh = (int)records[i * 17];
        memcpy(parts[i].world, records + i * 17 + 1, sizeof parts[i].world);
    }
    render2_set_parts(g_renderer, parts, count);
}

extern int r2js_copy_overlay(WGPUTexture texture, int w, int h);
/* the page's 2D layer (Module.r2OverlaySource) over the next frame: 1 when copied */
EMSCRIPTEN_KEEPALIVE int r2web_overlay(void)
{
    WGPUTexture t = render2_overlay_texture(g_renderer);
    return t ? r2js_copy_overlay(t, g_width, g_height) : 0;
}

/* the last frame's clips (render2_clips) as 12 floats at out: flags, eye xyz, car xyz; the player's ground gap: valid, xyz, gap */
EMSCRIPTEN_KEEPALIVE void r2web_clips(float *out)
{
    out[0] = (float)render2_clips(g_renderer, out + 1, out + 4);
    out[7] = (float)render2_ground_gap(g_renderer, out + 8, out + 11);   /* valid, x y z, gap */
}

EMSCRIPTEN_KEEPALIVE int r2web_car_contacts(float *out, int max) { return render2_car_contacts(g_renderer, out, max); }
/* each wheel's contact with the visible ground (render2/src/r2_contact.c: R2_WHEEL_FLOATS each) */
EMSCRIPTEN_KEEPALIVE float r2web_surface_height(float x, float z, float top) { return g_renderer ? render2_surface_height(g_renderer, x, z, top) : NAN; }
EMSCRIPTEN_KEEPALIVE void r2web_game_wheels(const float *records, int count) { if (g_renderer) render2_game_wheels(g_renderer, records, count); }
EMSCRIPTEN_KEEPALIVE int r2web_wheel_contacts(float *out, int max) { return g_renderer ? render2_wheel_contacts(g_renderer, out, max) : 0; }
EMSCRIPTEN_KEEPALIVE int r2web_track_texture(const uint8_t *rgba, int w, int h) { return render2_track_texture(g_renderer, rgba, w, h); }
EMSCRIPTEN_KEEPALIVE void r2web_track_lights(const float *records, int count) { render2_track_lights(g_renderer, records, count); }
EMSCRIPTEN_KEEPALIVE void r2web_track(const float *verts, int nverts, const int32_t *batches, int nbatches) { render2_track(g_renderer, verts, nverts, batches, nbatches); }

EMSCRIPTEN_KEEPALIVE void r2web_frame(double dt, float ex, float ey, float ez, float fx, float fy, float fz, float ux, float uy, float uz, float fovY,
                                       float aspect, float centreX, float centreY)
{
    WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
    wgpuSurfaceGetCurrentTexture(g_surface, &st);
    if (!st.texture) return;
    WGPUTextureView view = wgpuTextureCreateView(st.texture, NULL);
    R2Camera cam = { { ex, ey, ez }, { fx, fy, fz }, { ux, uy, uz }, fovY, 0.1f, aspect, { centreX, centreY } };
    render2_frame(g_renderer, &cam, view, dt);
    wgpuTextureViewRelease(view);
    wgpuTextureRelease(st.texture);
}

/* the passes' GPU times as "name=ms;..." */
EMSCRIPTEN_KEEPALIVE const char *r2web_pass_times(void)
{
    const char *names[32];
    float ms[32];
    int n = render2_pass_times(g_renderer, names, ms, 32);
    size_t at = 0;
    g_times[0] = 0;
    for (int i = 0; i < n && at < sizeof g_times - 64; i++) at += (size_t)snprintf(g_times + at, sizeof g_times - at, "%s=%.3f;", names[i], ms[i]);
    snprintf(g_times + at, sizeof g_times - at, "texture MB=%.1f;", r2_texture_bytes_total() / 1048576.0);
    return g_times;
}

int main(void) { return 0; }
