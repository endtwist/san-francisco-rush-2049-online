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
    float aspect;          /* tan(horizontal fov / 2) / tan(vertical fov / 2); 0: the output's width / height */
    float centre[2];       /* the view centre's offset in NDC (an off-centre projection); 0, 0: centred */
} R2Camera;

/* a car for this frame: a model (render2_car_model) placed by its world transform, with its lights' state */
typedef struct {
    int model;             /* index from render2_car_model, -1: not drawn */
    float world[16];       /* model -> world, column major */
    float paints[3][3];    /* the body's three paint colours (sRGB-encoded 0..1, as the pack's paint maps add them) */
    float brake;           /* 0..1: brake lights */
    float headlights;      /* 0..1 */
    float boost;           /* 0..1: the boost flame's light */
    float tint[3];         /* the game's combiner tint of the body's draws (its primitive colour, 0..1; 1 1 1 none): the look multiplies the
                            * pack's body by it too */
    int mesh;              /* model -1: the body drawn as this host mesh (render2_mesh: the game's own geometry), placed as a part; its
                            * bounds place the lights; -1 none */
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
int render2_car_ready(const R2Renderer *r, int model);   /* the model is loaded and drawable */
void render2_set_cars(R2Renderer *r, const R2Car *cars, int count);

/* a mesh the host hands over in memory (the game's own wheels, Rush2049-Win/src/hle_render2.c): length bytes at blob, all
 * little-endian: 'R2MS', u32 vertex count, u32 part count; per vertex 8 f32 (position, normal, uv); per part 5 u32 (first vertex,
 * vertex count, texture width, height, flags: 1 clamp s, 2 clamp t); then each part's texels (RGBA8, sRGB-encoded) in turn. Drawn as
 * triangles in vertex order, two-sided; a part whose texels have cut-out alpha is alpha tested. kind: R2_MESH_WHEEL (rubber and metal
 * told apart by the texel's brightness). Returns the mesh's index, -1 on failure. */
enum { R2_MESH_PLAIN = 0, R2_MESH_WHEEL = 2, R2_MESH_BLENDED = 7 };   /* blended: drawn alpha over the opaque (a car's sheen shell) */
int render2_mesh(R2Renderer *r, const uint8_t *blob, size_t length, int kind);

/* the meshes' placements for this frame (the wheels): mesh index and model -> world (column major) */
typedef struct { int mesh; float world[16]; } R2Part;
enum { R2_MAX_PARTS = 128, R2_MAX_MESHES = 128 };
void render2_set_parts(R2Renderer *r, const R2Part *parts, int count);

/* the game's own track for this frame (drawn with the rebuilt stretch: the host leaves the stretch's own N64 triangles out): a texture
 * (RGBA8, sRGB-encoded; its index), then each frame nverts vertices of 10 floats (world position, uv, the game's vertex shade rgba 0..1,
 * the tile's wrap flags: 1 mirror s, 2 mirror t, 4 clamp s, 8 clamp t), triangles in order, in nbatches batches of 4 ints (first
 * vertex, vertex count, texture index or -1, kind: 1 cut out, 2 decal, 16 additive, 32 soft alpha: drawn blended after the opaque; 64
 * one of the game's effects or pickups: sparks, smoke, a coin, never a surface a wheel stands on) */
int render2_track_texture(R2Renderer *r, const uint8_t *rgba, int width, int height);
void render2_track(R2Renderer *r, const float *vertices, int nverts, const int32_t *batches, int nbatches);
/* the track's own lights this frame (the game's lamp glows, hle_render2.c): count records of 6 floats, world position and radiance (W/sr,
 * linear); point lights, scaled by the setting track_lights (0: none) */
enum { R2_MAX_TRACK_LIGHTS = 256 };
void render2_track_lights(R2Renderer *r, const float *records, int count);

/* the host's 2D layer for the next frame (a HUD): an RGBA8 texture of the output's size (COPY_DST, RENDER_ATTACHMENT) the host fills with
 * premultiplied, display-encoded pixels before render2_frame; the tone map lays it over the picture pixel for pixel. NULL before the
 * first frame. A frame without this call has no layer. */
WGPUTexture render2_overlay_texture(R2Renderer *r);

/* where the rebuilt street's solids (walls, stairs, trees: not its level ground) stand in the game's open space, as of the last frame: bit 0
 * the eye within 0.25 m of one (eyeAt: where), bit 1 the player's car (the car nearest the eye) touching one (carAt) */
int render2_clips(const R2Renderer *r, float eyeAt[3], float carAt[3]);
/* the player's car (nearest the eye) as of the last frame: where it is and its body's lowest point less the rebuilt ground under it
 * (metres; the game's own car stands on the game's road: the difference of the two roads there, when it is not in the air); 0: none */
int render2_ground_gap(const R2Renderer *r, float at[3], float *gap);
/* each car's contact with the rebuilt ground, as of the last frame (the parity judge, tools/parity): per car record R2_CONTACT_FLOATS floats:
 * its lift onto the rebuilt ground (metres), its gap to that ground before the lift (each wheel's lowest point over the ground under it;
 * NaN: no ground under it), the contacts measured, 1; its body model's bounds (lo[3], hi[3]); its model -> world transform as drawn (16,
 * column-major, the lift in it). NaN everywhere for a record that is not a body (a hood). Returns the number of car records. */
#define R2_CONTACT_FLOATS 26
int render2_car_contacts(const R2Renderer *r, float *out, int max);
/* each game wheel near the eye against the ground render2 draws (30 floats: car, centre xyz, lowest y, world top y, track top y, surfaces
 * within 1.5 cm of the top, top source 1 world / 2 track, half width, radius, shadow strength, forward xz, top y, surfaces counted (world + 100 x track),
 * the game's height of that tyre over its road (metres, 0 on the ground; NaN: the game sent none near it), the wheel's travel against its
 * body (metres, + down out of the arch), its game tyre (an index; + 1000: a second part drawn for that tyre, moved with the lowest; -1
 * none), the step still easing out of it (metres); the highest surface within reach before the game's road capped it, and its id (a world
 * triangle; -2 - a game track batch's texture; -1 none), the game's road under the wheel (the plane through its car's tyres), how far the
 * wheel went down in all past its car's drop, the body's tilt onto its wheels and the tilt fitted before the limits (degrees), what was
 * left of where the wheel should stand (metres, + it stands over it), the body's own drop at its middle, the body's lift (metres: its
 * wheels' travel could not keep a tyre on the ground out of the road), how much sooner its tilt came in than eased (0 .. 1));
 * returns how many */
int render2_wheel_contacts(const R2Renderer *r, float *out, int max);
/* the game's tyres this frame (4 floats each, glTF metres: the physics' contact point x, y, z; its height over the road, 0 while on the
 * ground): a drawn wheel settles onto the surface under it while the game has it on the ground, and keeps the game's height over it in
 * the air (r2_contact.c). Without them render2 judges from the drawn gap alone */
void render2_game_wheels(R2Renderer *r, const float *records, int count);
/* the highest surface render2 draws over (x, z) no higher than top (metres; NaN: none) */
float render2_surface_height(const R2Renderer *r, float x, float z, float top);
/* render2_mesh's mesh `id` rebuilt from a new blob (the same object seen with more of its triangles); returns id, -1 when it fails */
int render2_mesh_replace(R2Renderer *r, int id, const uint8_t *blob, size_t length, int kind);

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
