/* render2/include/render2.h — render2: the remastered world's renderer (C, WebGPU through webgpu.h).
 *
 * One codebase for the browser (Emscripten's emdawnwebgpu) and, later, the Mac (Dawn or wgpu-native over Metal). It draws the
 * remastered world (a rebuilt stretch exported from Blender as glTF 2.0) and the cars, HDR end to end:
 *   frame graph   render2/src/r2_graph.c: passes declare what they read and write; the graph orders them, allocates their
 *                 transient targets and times each pass on the GPU (timestamp queries)
 *   passes        shadow cascades (the moon) -> depth/normal/motion prepass -> light clusters (compute) -> ambient occlusion ->
 *                 forward PBR (clustered punctual lights, lightmap GI, probes) -> sky -> screen-space reflections + probes ->
 *                 froxel volumetric fog (compute) -> composite -> TAA -> bloom -> tone map (Blender's AgX view, a 3D LUT)
 * The game never sees it: the host hands it each frame's camera, the cars' transforms and lights, and it draws; the sim, the
 * netcode and the online code are untouched.
 *
 * World space: glTF space of the loaded scene (metres, y up). The host converts the game's camera into it (render2_game.h). */
#ifndef RENDER2_H
#define RENDER2_H

#include <stdint.h>
#include <webgpu/webgpu.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct R2Renderer R2Renderer;

typedef struct {
    float eye[3];          /* world position */
    float forward[3];      /* view direction (unit) */
    float up[3];           /* the world's up hint (0, 1, 0 normally) */
    float fovY;            /* vertical field of view, radians */
    float nearZ;           /* near plane (metres); the far plane is at infinity (reversed z) */
} R2Camera;

/* a car for this frame: a model (render2_car_model) placed by its world transform, with its lights' state */
typedef struct {
    int model;             /* index from render2_car_model, -1: not drawn */
    float world[16];       /* model -> world, column major */
    float paints[3][3];    /* the body's three paint colours (sRGB-encoded 0..1, as the pack's paint maps add them) */
    float brake;           /* 0..1: brake lights */
    float headlights;      /* 0..1 */
    float boost;           /* 0..1: the boost flame's light */
} R2Car;

enum { R2_MAX_CARS = 16 };

typedef struct {
    int width, height;                 /* the output (the canvas / drawable) in pixels */
    WGPUTextureFormat outputFormat;    /* the surface's format */
} R2Output;

/* the renderer on a device; scenePath: the scene folder holding render2.json (render2/src/r2_assets.c) */
R2Renderer *render2_create(WGPUInstance instance, WGPUDevice device, const R2Output *out);
void render2_destroy(R2Renderer *r);
int render2_load_scene(R2Renderer *r, const char *sceneFolder);   /* starts loading; 0 when the folder's manifest was read */
float render2_load_progress(const R2Renderer *r);                  /* 0..1 */
int render2_ready(const R2Renderer *r);                            /* the scene is loaded and its probes captured */
void render2_pump(R2Renderer *r);                                  /* once loaded: bakes the lights' shadows and the probes (a frame does it too) */
void render2_resize(R2Renderer *r, int width, int height);

/* the cars: a GLB per model (loaded in the background), then each frame's placements */
int render2_car_model(R2Renderer *r, const char *glbPath);
void render2_set_cars(R2Renderer *r, const R2Car *cars, int count);

/* one frame into target (the surface's current texture view); dt in seconds (TAA, exposure adaptation) */
void render2_frame(R2Renderer *r, const R2Camera *camera, WGPUTextureView target, double dt);

/* the GPU time of each pass over the last measured frames (ms): name i of count; 0 when the device has no timestamp queries */
int render2_pass_times(const R2Renderer *r, const char **names, float *ms, int max);

/* a named tuning value (exposure, bloom, fog density scale, ...): render2/src/r2_settings.c lists them */
int render2_set(R2Renderer *r, const char *name, float value);
float render2_get(const R2Renderer *r, const char *name);
/* a debug view: 0 the final image, 1 albedo, 2 normals, 3 roughness, 4 direct light, 5 GI, 6 SSR, 7 AO, 8 fog, 9 light count */
void render2_debug_view(R2Renderer *r, int view);

#ifdef __cplusplus
}
#endif
#endif
