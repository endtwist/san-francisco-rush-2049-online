/* render2/src/r2_assets.c — a scene folder and its files, loaded asynchronously through the platform (r2_platform.h).
 *
 * <folder>/render2.json, the manifest (tools/render2/pack_scene.py writes it):
 *   model          the glTF (.gltf + buffers + images, or .glb)
 *   sky            the sky: an equirectangular HDR image as .r2hdr ('R2HF', width, height, then RGBA half floats, row 0 the top)
 *   lightmap       the baked indirect light: 2 x 2 RGBM tiles (PNG; rgb * a * 16), on the materials' TEXCOORD_1 (extras.rhle_lightmap)
 *   fog            the height fog (fog.json of the export)
 *   lut            the view transform as a 3D LUT (.r2lut: tools/render2/agx_lut.py)
 *   probes         reflection probe positions and radii [x, y, z, r] (glTF space): captured by the renderer (r2_probes.c)
 *   exposure_ev, light_radius, sky_intensity   the look's defaults
 *   settings       {name: value}: render2's settings (render2_set) for this scene
 * Every path is relative to the folder. */
#include "r2_internal.h"
#include "r2_json.h"
#include "r2_math.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { R2Renderer *r; R2GpuModel *model; R2GltfDoc *doc; int pending; } ModelLoad;
typedef struct { ModelLoad *load; int buffer; } BufferFetch;
typedef struct { R2Renderer *r; int tile; R2Texture2 temporary; } TileLoad;

static float half_to_float(uint16_t h)
{
    uint32_t sign = (uint32_t)(h & 0x8000) << 16, exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF, bits;
    if (exponent == 0) {
        if (mantissa == 0) bits = sign;
        else {   /* subnormal */
            exponent = 127 - 15 + 1;
            while (!(mantissa & 0x400)) { mantissa <<= 1; exponent--; }
            bits = sign | (exponent << 23) | ((mantissa & 0x3FF) << 13);
        }
    } else if (exponent == 31) bits = sign | 0x7F800000 | (mantissa << 13);
    else bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static void join(char *out, size_t n, const char *folder, const char *file) { snprintf(out, n, "%s/%s", folder, file); }

/* ---------------------------------------------------------------- models */

static void model_built(ModelLoad *load)
{
    const char *error = NULL;
    R2GpuModel *g = load->model;
    if (r2_gltf_build(load->doc, &g->model, &error) != 0) R2_LOG("%s: %s", g->path, error ? error : "not built");
    else if (r2_model_upload(load->r, g) != 0) R2_LOG("%s: no geometry", g->path);
    else if (g == &load->r->world) { r2_build_lights(load->r); load->r->frameGroupsDirty = 1; }
    load->r->pendingLoads--;
    free(load);
}

static void buffer_fetched(void *user, uint8_t *bytes, size_t length)
{
    BufferFetch *f = user;
    ModelLoad *load = f->load;
    if (bytes) r2_gltf_set_buffer(load->doc, f->buffer, bytes, length);
    free(f);
    if (--load->pending == 0) model_built(load);
}

static void model_fetched(void *user, uint8_t *bytes, size_t length)
{
    ModelLoad *load = user;
    R2GpuModel *g = load->model;
    const char *error = NULL;
    load->doc = bytes ? r2_gltf_parse(bytes, length, &error) : NULL;
    free(bytes);
    if (!load->doc) { R2_LOG("%s: %s", g->path, bytes ? error : "not found"); load->r->pendingLoads--; free(load); return; }
    char folder[512];
    snprintf(folder, sizeof folder, "%s", g->path);
    char *slash = strrchr(folder, '/');
    if (slash) *slash = 0; else snprintf(folder, sizeof folder, ".");
    int n = r2_gltf_buffer_count(load->doc);
    load->pending = 1;   /* held until every fetch has started */
    for (int i = 0; i < n; i++) {
        const char *uri = r2_gltf_buffer_uri(load->doc, i);
        if (!uri) continue;
        BufferFetch *f = malloc(sizeof *f);
        if (!f) continue;
        f->load = load; f->buffer = i;
        load->pending++;
        char path[1024];
        join(path, sizeof path, folder, uri);
        r2_platform_fetch(path, buffer_fetched, f);
    }
    if (--load->pending == 0) model_built(load);
}

static void load_model(R2Renderer *r, R2GpuModel *g, const char *path)
{
    ModelLoad *load = calloc(1, sizeof *load);
    if (!load) return;
    load->r = r; load->model = g;
    snprintf(g->path, sizeof g->path, "%s", path);
    r->pendingLoads++; r->totalLoads++;
    r2_platform_fetch(path, model_fetched, load);
}

void r2_assets_load_car(R2Renderer *r, int index, const char *path)
{
    if (index < 0 || index >= R2_MAX_CARS) return;
    load_model(r, &r->cars[index], path);
}

/* ---------------------------------------------------------------- lights */

void r2_build_lights(R2Renderer *r)
{
    const R2Model *m = &r->world.model;
    r->nlights = 0;
    r->hasMoon = 0;
    for (int i = 0; i < m->nlights && r->nlights < R2_MAX_LIGHTS; i++) {
        const R2Light *l = &m->lights[i];
        /* glTF photometric units back to Cycles' radiometric ones: candela / 683 = W/sr, lux / 683 = W/m2 */
        float scale = l->intensity / 683.0f;
        if (l->type == R2_LIGHT_DIRECTIONAL) {
            for (int k = 0; k < 3; k++) { r->moonDirection[k] = -l->direction[k]; r->moonIrradiance[k] = l->color[k] * scale; }
            r->hasMoon = 1;
            continue;
        }
        R2GpuLight *g = &r->lights[r->nlights++];
        memset(g, 0, sizeof *g);
        memcpy(g->position, l->position, sizeof g->position);
        memcpy(g->direction, l->direction, sizeof g->direction);
        /* a Blender area light the export turned into a spot (tools/rebuild/export_v2.py area_to_spot): Cycles' area light of power P
         * radiates P / pi W/sr along its axis with a cosine falloff, the export's spot P / 4pi in its cone: 4 x, and the cosine lobe */
        size_t nl = strlen(l->name);
        int area = l->type == R2_LIGHT_SPOT && nl > 5 && !strcmp(l->name + nl - 5, "_spot");
        if (area) scale *= 4.0f;
        for (int k = 0; k < 3; k++) g->radiance[k] = l->color[k] * scale * r->lightScale;
        g->kind = area ? 2u : l->type == R2_LIGHT_SPOT ? 1u : 0u;
        float cosOuter = cosf(l->outerCone), cosInner = cosf(l->innerCone);
        g->spotScale = 1.0f / fmaxf(cosInner - cosOuter, 1e-3f);
        g->spotOffset = -cosOuter * g->spotScale;
        float peak = fmaxf(g->radiance[0], fmaxf(g->radiance[1], g->radiance[2]));
        g->range = l->range > 0 ? l->range : sqrtf(peak / fmaxf(r->lightThreshold, 1e-6f));
        /* (an area light: its emitter's size, a sheen over the wet road rather than a point's glint) */
        g->radius = area && r->areaLightRadius > 0 ? r->areaLightRadius : r->lightRadius;
        if (area && r->areaLightRadius > 0) g->near = r->areaLightRadius;   /* (and no brighter nearer than its size: a wide emitter's light is bounded close up) */
    }
    r->nstaticLights = r->nlights;   /* the cars' lights follow (r2_cars.c) */
    if (r->nlights) wgpuQueueWriteBuffer(r->queue, r->lightBuffer, 0, r->lights, sizeof(R2GpuLight) * (size_t)r->nlights);
    if (r->lightShadowsBaked) r2_light_shadows_bake(r);   /* new ranges: new faces */
    float mean = 0;
    for (int i = 0; i < r->nlights; i++) mean += r->lights[i].range;
    R2_LOG("lights: %d punctual (mean range %.0f m)%s", r->nlights, r->nlights ? mean / (float)r->nlights : 0, r->hasMoon ? ", the moon" : "");
}

/* ---------------------------------------------------------------- the sky, the LUT */

typedef struct { R2Renderer *r; int probe; } HdrLoad;   /* probe -1: the sky */

/* an .r2hdr into an RGBA16F texture with its mips */
static int upload_hdr(R2Renderer *r, const uint8_t *bytes, size_t length, R2Texture2 *dst, const char *label)
{
    uint32_t w = 0, h = 0;
    if (!bytes || length < 16 || memcmp(bytes, "R2HF", 4)) return 0;
    memcpy(&w, bytes + 4, 4); memcpy(&h, bytes + 8, 4);
    if ((size_t)w * h * 8 + 16 > length) return 0;
    r2_texture_free(dst);
    int mips = r2_mip_count((int)w, (int)h);
    *dst = r2_texture(r->device, label, (int)w, (int)h, 1, mips, WGPUTextureFormat_RGBA16Float,
                      WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_RenderAttachment,
                      WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    WGPUTexelCopyTextureInfo t = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    t.texture = dst->texture;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = w * 8;
    layout.rowsPerImage = h;
    WGPUExtent3D size = { w, h, 1 };
    wgpuQueueWriteTexture(r->queue, &t, bytes + 16, (size_t)w * h * 8, &layout, &size);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
    r2_generate_mips(r, enc, dst->texture, WGPUTextureFormat_RGBA16Float, (int)w, (int)h, mips, 0);
    WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
    wgpuQueueSubmit(r->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    wgpuCommandEncoderRelease(enc);
    return 1;
}

static void probe_fetched(void *user, uint8_t *bytes, size_t length)
{
    HdrLoad *load = user;
    R2Renderer *r = load->r;
    r->pendingLoads--;
    if (upload_hdr(r, bytes, length, &r->probeImages[load->probe], "probe image")) r->probeImagesLoaded++;
    else R2_LOG("probe %d: not an .r2hdr", load->probe);
    free(bytes);
    free(load);
}

static void sky_fetched(void *user, uint8_t *bytes, size_t length)
{
    R2Renderer *r = user;
    r->pendingLoads--;
    uint32_t w = 0, h = 0;
    if (!upload_hdr(r, bytes, length, &r->sky, "sky")) { R2_LOG("sky: not an .r2hdr"); free(bytes); return; }
    memcpy(&w, bytes + 4, 4); memcpy(&h, bytes + 8, 4);
    const uint16_t *px = (const uint16_t *)(bytes + 16);
    /* the mean radiance (solid-angle weighted): the fog's and the probes-less ambient's sky light */
    double sum[3] = { 0, 0, 0 }, weight = 0;
    for (uint32_t y = 0; y < h; y += 4) {
        double wy = sin(3.14159265 * (y + 0.5) / h);
        for (uint32_t x = 0; x < w; x += 4) {
            for (int k = 0; k < 3; k++) sum[k] += half_to_float(px[((size_t)y * w + x) * 4 + (size_t)k]) * wy;
            weight += wy;
        }
    }
    for (int k = 0; k < 3; k++) r->skyMean[k] = weight > 0 ? (float)(sum[k] / weight) : 0;
    free(bytes);
    r->frameGroupsDirty = 1;
    R2_LOG("sky: %ux%u, mean radiance %.4f %.4f %.4f", w, h, r->skyMean[0], r->skyMean[1], r->skyMean[2]);
}

static void lut_fetched(void *user, uint8_t *bytes, size_t length)
{
    R2Renderer *r = user;
    r->pendingLoads--;
    uint32_t n = 0;
    if (!bytes || length < 16 || memcmp(bytes, "R2LT", 4)) { R2_LOG("lut: not an .r2lut (the raw display curve is used)"); free(bytes); return; }
    memcpy(&n, bytes + 4, 4);
    memcpy(&r->lutLogMin, bytes + 8, 4);
    memcpy(&r->lutLogMax, bytes + 12, 4);
    if ((size_t)n * n * n * 8 + 16 > length) { free(bytes); return; }
    r2_texture_free(&r->lut3d);
    r->lut3d = r2_texture(r->device, "view transform", (int)n, (int)n, (int)n, 1, WGPUTextureFormat_RGBA16Float,
                          WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst, WGPUTextureDimension_3D, WGPUTextureViewDimension_3D);
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = r->lut3d.texture;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = n * 8;
    layout.rowsPerImage = n;
    WGPUExtent3D size = { n, n, n };
    wgpuQueueWriteTexture(r->queue, &dst, bytes + 16, (size_t)n * n * n * 8, &layout, &size);
    r->lutSize = (int)n;
    free(bytes);
    r->frameGroupsDirty = 1;
}

/* ---------------------------------------------------------------- the lightmap's tiles */

static WGPUTexture tile_create(void *user, int w, int h)
{
    TileLoad *t = user;
    t->temporary = r2_texture(t->r->device, "lightmap tile", w, h, 1, 1, WGPUTextureFormat_RGBA8Unorm,
                              WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst | WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding,
                              WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
    return t->temporary.texture;
}

static int g_tilesLanded;

static void tile_done(void *user, int ok)
{
    TileLoad *t = user;
    R2Renderer *r = t->r;
    r->pendingLoads--;
    if (ok && t->temporary.texture) {
        int T = t->temporary.width;
        if (!r->lightmap.texture || r->lightmap.width != 2 * T) {
            r2_texture_free(&r->lightmap);
            r->lightmap = r2_texture(r->device, "lightmap", 2 * T, 2 * T, 1, r2_mip_count(2 * T, 2 * T), WGPUTextureFormat_RGBA8Unorm,
                                     WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_RenderAttachment,
                                     WGPUTextureDimension_2D, WGPUTextureViewDimension_2D);
            g_tilesLanded = 0;
            r->frameGroupsDirty = 1;   /* the frame groups held the placeholder */
        }
        WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(r->device, NULL);
        WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT, dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        src.texture = t->temporary.texture;
        dst.texture = r->lightmap.texture;
        dst.origin = (WGPUOrigin3D){ (uint32_t)((t->tile % 2) * T), (uint32_t)((t->tile / 2) * T), 0 };
        WGPUExtent3D size = { (uint32_t)T, (uint32_t)T, 1 };
        wgpuCommandEncoderCopyTextureToTexture(enc, &src, &dst, &size);
        if (++g_tilesLanded == 4) r2_generate_mips(r, enc, r->lightmap.texture, WGPUTextureFormat_RGBA8Unorm, 2 * T, 2 * T, r->lightmap.mips, 0);
        WGPUCommandBuffer cb = wgpuCommandEncoderFinish(enc, NULL);
        wgpuQueueSubmit(r->queue, 1, &cb);
        wgpuCommandBufferRelease(cb);
        wgpuCommandEncoderRelease(enc);
        if (g_tilesLanded == 4) { r->hasLightmap = 1; r->frameGroupsDirty = 1; R2_LOG("lightmap: %dx%d RGBM", 2 * T, 2 * T); }
    }
    r2_texture_free(&t->temporary);
    free(t);
}

/* the lightmap as one KTX2 file (RGBM in BC3, its mips in the file: tools/rebuild/phase2_export.py) */
static void lightmap_fetched(void *user, uint8_t *bytes, size_t length)
{
    R2Renderer *r = user;
    r->pendingLoads--;
    R2Texture2 t = { 0 };
    if (r2_ktx2_texture(r, bytes, length, 0, "lightmap", &t)) {
        r2_texture_free(&r->lightmap);
        r->lightmap = t;
        r->hasLightmap = 1;
        r->frameGroupsDirty = 1;
        R2_LOG("lightmap: %dx%d RGBM (KTX2)", t.width, t.height);
    }
    free(bytes);
}

/* ---------------------------------------------------------------- the manifest */

static void fog_fetched(void *user, uint8_t *bytes, size_t length)
{
    R2Renderer *r = user;
    r->pendingLoads--;
    R2Json *j = bytes ? r2_json_parse((const char *)bytes, length) : NULL;
    free(bytes);
    if (!j) { R2_LOG("fog: unreadable (no fog)"); return; }
    r->fog[0] = (float)r2_json_number(r2_json_get(j, "density_per_m_at_bottom"), 0);
    r->fog[1] = (float)r2_json_number(r2_json_get(j, "density_per_m_at_top"), 0);
    r->fog[2] = (float)r2_json_number(r2_json_get(j, "bottom_height_m"), 0);
    r->fog[3] = (float)r2_json_number(r2_json_get(j, "top_height_m"), 100);
    r->fogBox[0] = (float)r2_json_number(r2_json_get(j, "box_min_z_m"), -1e4);
    r->fogBox[1] = (float)r2_json_number(r2_json_get(j, "box_max_z_m"), 1e4);
    r->fogBox[2] = (float)r2_json_number(r2_json_get(j, "anisotropy"), 0.5);
    r->fogBox[3] = 1;
    r->fogAlbedo[0] = r->fogAlbedo[1] = r->fogAlbedo[2] = 1;
    r2_json_floats(r2_json_get(j, "colour_linear"), r->fogAlbedo, 3);
    r2_json_free(j);
    R2_LOG("fog: %.4f..%.4f /m over y %.0f..%.0f m, g %.2f", r->fog[0], r->fog[1], r->fog[2], r->fog[3], r->fogBox[2]);
}

static void manifest_fetched(void *user, uint8_t *bytes, size_t length)
{
    R2Renderer *r = user;
    r->pendingLoads--;
    R2Json *j = bytes ? r2_json_parse((const char *)bytes, length) : NULL;
    free(bytes);
    if (!j) { R2_LOG("%s/render2.json: missing or not JSON", r->sceneFolder); return; }
    char path[1024];
    const char *s;
    if ((s = r2_json_string(r2_json_get(j, "model")))) { join(path, sizeof path, r->sceneFolder, s); load_model(r, &r->world, path); }
    else {
        /* no world model (the game's own track remastered in place: its geometry comes every frame, render2_track): an empty world, no
         * scene lights; the moon from the manifest (direction towards the moon, irradiance W/m2) */
        r->world.ready = 1;
        r->nlights = r->nstaticLights = 0;
        const R2Json *moon = r2_json_get(j, "moon");
        float dir[3], irr[3];
        if (moon && r2_json_floats(r2_json_get(moon, "direction"), dir, 3) == 3 && r2_json_floats(r2_json_get(moon, "irradiance"), irr, 3) == 3) {
            float l = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
            for (int k = 0; k < 3 && l > 0; k++) { r->moonDirection[k] = dir[k] / l; r->moonIrradiance[k] = irr[k]; }
            r->hasMoon = l > 0;
        }
        r->frameGroupsDirty = 1;
        R2_LOG("scene: no world model (the track comes per frame)%s", r->hasMoon ? ", the moon" : "");
    }
    if ((s = r2_json_string(r2_json_get(j, "sky")))) { join(path, sizeof path, r->sceneFolder, s); r->pendingLoads++; r->totalLoads++; r2_platform_fetch(path, sky_fetched, r); }
    if ((s = r2_json_string(r2_json_get(j, "lut")))) { join(path, sizeof path, r->sceneFolder, s); r->pendingLoads++; r->totalLoads++; r2_platform_fetch(path, lut_fetched, r); }
    if ((s = r2_json_string(r2_json_get(j, "fog")))) { join(path, sizeof path, r->sceneFolder, s); r->pendingLoads++; r->totalLoads++; r2_platform_fetch(path, fog_fetched, r); }
    const R2Json *tiles = r2_json_get(j, "lightmap");
    if ((s = r2_json_string(tiles)) && r2_is_ktx2(s)) {
        join(path, sizeof path, r->sceneFolder, s);
        r->pendingLoads++; r->totalLoads++;
        r2_platform_fetch(path, lightmap_fetched, r);
        tiles = NULL;
    }
    for (int k = 0; tiles && k < 4 && k < tiles->n; k++) {
        if (!(s = r2_json_string(&tiles->kids[k]))) continue;
        TileLoad *t = calloc(1, sizeof *t);
        if (!t) continue;
        t->r = r; t->tile = k;
        join(path, sizeof path, r->sceneFolder, s);
        r->pendingLoads++; r->totalLoads++;
        r2_platform_load_image(path, tile_create, tile_done, t);
    }
    const R2Json *probes = r2_json_get(j, "probes");
    r->nprobes = 0;
    for (int k = 0; probes && k < probes->n && r->nprobes < R2_MAX_PROBES; k++)
        if (r2_json_floats(&probes->kids[k], r->probePos[r->nprobes], 4) == 4) r->nprobes++;
    const R2Json *images = r2_json_get(j, "probe_images");
    r->nprobeImages = 0;
    for (int k = 0; images && k < images->n && k < r->nprobes; k++) {
        if (!(s = r2_json_string(&images->kids[k]))) continue;
        HdrLoad *load = malloc(sizeof *load);
        if (!load) continue;
        load->r = r; load->probe = k;
        join(path, sizeof path, r->sceneFolder, s);
        r->pendingLoads++; r->totalLoads++; r->nprobeImages++;
        r2_platform_fetch(path, probe_fetched, load);
    }
    r->exposureEv = (float)r2_json_number(r2_json_get(j, "exposure_ev"), r->exposureEv);
    r->lightRadius = (float)r2_json_number(r2_json_get(j, "light_radius"), r->lightRadius);
    r->skyScale = (float)r2_json_number(r2_json_get(j, "sky_intensity"), r->skyScale);
    /* the scene's own values of render2's settings (r2_settings.c names): a rebuilt scene that brings its own lamps turns the lights
     * render2 makes from the game's track draws (track_lights) down, for one */
    const R2Json *set = r2_json_get(j, "settings");
    for (int i = 0; set && set->keys && i < set->n; i++) render2_set(r, set->keys[i], (float)r2_json_number(&set->kids[i], 0));
    r2_json_free(j);
}

void r2_assets_load_scene(R2Renderer *r, const char *folder)
{
    snprintf(r->sceneFolder, sizeof r->sceneFolder, "%s", folder);
    char path[1024];
    join(path, sizeof path, folder, "render2.json");
    r->pendingLoads++; r->totalLoads++;
    r2_platform_fetch(path, manifest_fetched, r);
}
