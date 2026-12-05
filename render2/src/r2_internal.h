/* render2/src/r2_internal.h — the renderer's state, shared by its sources */
#ifndef R2_INTERNAL_H
#define R2_INTERNAL_H

#include "../include/render2.h"
#include "r2_gltf.h"
#include "r2_platform.h"

#include <stddef.h>
#include <stdint.h>

#define R2_LOG(...) r2_platform_log(__VA_ARGS__)

enum {
    R2_CASCADES = 3,
    R2_SHADOW_SIZE = 2048,
    R2_MAX_PROBES = 8,
    R2_PROBE_SIZE = 256,
    R2_CLUSTER_X = 16, R2_CLUSTER_Y = 9, R2_CLUSTER_Z = 24,
    R2_MAX_LIGHTS_PER_CLUSTER = 96,
    R2_MAX_LIGHTS = 1024,
    R2_FROXEL_X = 160, R2_FROXEL_Y = 90, R2_FROXEL_Z = 64,
    R2_BLOOM_LEVELS = 6,
    R2_CAR_CARDS = 4,             /* light cards per car (r2_cars.c) */
    R2_MAX_WHEELS = 64, R2_WHEEL_FLOATS = 30,   /* the wheels' contact with the visible ground (r2_contact.c) */
    R2_CONTACT_SHADOWS = 32,      /* contact shadows in the frame's uniforms (two vec4 each: common.wgsl Frame.contacts) */
    /* objects: 0 the world, 1.. the cars, then the host's parts (the wheels), then the cars' light cards */
    R2_OBJECT_PARTS = 1 + R2_MAX_CARS, R2_OBJECT_CARDS = R2_OBJECT_PARTS + R2_MAX_PARTS,
    R2_MAX_OBJECTS = R2_OBJECT_CARDS + R2_MAX_CARS * R2_CAR_CARDS,
    R2_MAX_PASSES = 24,
    R2_MAX_RESOURCES = 32,
    R2_LIGHT_TILE = 128, R2_LIGHT_ATLAS = 4096,   /* the lights' baked shadows: 1024 faces of 128 px (r2_light_shadows.c) */
    R2_SHADOW_SLOTS = R2_CASCADES + (R2_LIGHT_ATLAS / R2_LIGHT_TILE) * (R2_LIGHT_ATLAS / R2_LIGHT_TILE),
};

/* ---------------------------------------------------------------- GPU helpers (r2_gpu.c) */
typedef struct {
    WGPUTexture texture;
    WGPUTextureView view;        /* all mips (and layers, as the dimension says) */
    int width, height, depthOrLayers, mips;
    WGPUTextureFormat format;
} R2Texture2;

WGPUShaderModule r2_shader(WGPUDevice d, const char *label, const char *const *parts, int nparts);
R2Texture2 r2_texture(WGPUDevice d, const char *label, int w, int h, int layers, int mips, WGPUTextureFormat f, WGPUTextureUsage usage,
                      WGPUTextureDimension dim, WGPUTextureViewDimension viewDim);
void r2_texture_free(R2Texture2 *t);
double r2_texture_bytes_total(void);   /* every live texture's GPU bytes (all levels) */
WGPUTextureView r2_view(WGPUTexture t, WGPUTextureViewDimension dim, int baseMip, int mips, int baseLayer, int layers);
WGPUBuffer r2_buffer(WGPUDevice d, const char *label, uint64_t size, WGPUBufferUsage usage);
WGPUSampler r2_sampler(WGPUDevice d, WGPUAddressMode wrap, WGPUFilterMode filter, WGPUCompareFunction compare, int anisotropy);
WGPUComputePipeline r2_compute_pipeline(WGPUDevice d, const char *label, WGPUShaderModule m, const char *entry);
WGPURenderPipeline r2_fullscreen_pipeline(WGPUDevice d, const char *label, WGPUShaderModule m, const char *fragmentEntry, WGPUTextureFormat target);
int r2_mip_count(int w, int h);
/* KTX2 block-compressed textures (r2_ktx2.c): BC on the GPU where the device has it, else decoded to RGBA8 */
int r2_is_ktx2(const char *name);

typedef struct { uint32_t binding; WGPUBuffer buffer; uint64_t size; WGPUSampler sampler; WGPUTextureView view; } R2Bind;
#define R2_BUF(b, buf) ((R2Bind){ (b), (buf), WGPU_WHOLE_SIZE, NULL, NULL })
#define R2_BUF_SIZED(b, buf, sz) ((R2Bind){ (b), (buf), (sz), NULL, NULL })
#define R2_SMP(b, s) ((R2Bind){ (b), NULL, 0, (s), NULL })
#define R2_TEX(b, v) ((R2Bind){ (b), NULL, 0, NULL, (v) })
WGPUBindGroup r2_bind_group(WGPUDevice d, WGPUBindGroupLayout layout, const R2Bind *entries, int count);
void r2_compute(WGPUComputePassEncoder pass, WGPUComputePipeline p, WGPUBindGroup g, uint32_t x, uint32_t y, uint32_t z);

/* the mip chain of a 2D texture (array layer `layer`) by successive half-size draws (any renderable colour format) */
void r2_generate_mips(R2Renderer *r, WGPUCommandEncoder enc, WGPUTexture t, WGPUTextureFormat f, int w, int h, int mips, int layer);
int r2_ktx2_texture(R2Renderer *r, const uint8_t *bytes, size_t length, int srgb, const char *label, R2Texture2 *out);

/* ---------------------------------------------------------------- frame graph (r2_graph.c) */
enum { R2_READ_SAMPLED = 1, R2_WRITE_STORAGE = 2, R2_WRITE_ATTACHMENT = 4, R2_READ_STORAGE = 8 };

typedef struct {
    char name[32];
    WGPUTextureFormat format;
    float scale;                  /* of the output size (0: a fixed size) */
    int width, height, depth;     /* fixed size (scale 0) or the computed one */
    int mips;
    WGPUTextureDimension dimension;
    WGPUTextureViewDimension viewDimension;
    WGPUTextureUsage usage;       /* from the passes' declared accesses */
    int history;                  /* kept from frame to frame (ping-pong pairs are two resources) */
    R2Texture2 tex;
} R2Resource;

typedef struct R2PassContext {
    WGPUCommandEncoder encoder;
    const WGPUPassTimestampWrites *timestamps;   /* NULL without timestamp queries */
} R2PassContext;

typedef void (*R2PassRun)(R2Renderer *r, const R2PassContext *c);

typedef struct {
    char name[24];
    R2PassRun run;
    int reads[8], nreads;
    int writes[8], nwrites;
    int enabled;
} R2Pass;

typedef struct {
    R2Resource resources[R2_MAX_RESOURCES]; int nresources;
    R2Pass passes[R2_MAX_PASSES]; int npasses;
    int width, height;
    WGPUQuerySet queries;
    WGPUBuffer queryResolve, queryRead;
    int queryMapping;             /* a readback in flight */
    double passMs[R2_MAX_PASSES]; int measured;
    int allocated;
} R2Graph;

int r2_graph_resource(R2Graph *g, const char *name, WGPUTextureFormat f, float scale, int w, int h, int depth, int mips,
                      WGPUTextureDimension dim, WGPUTextureViewDimension viewDim);
int r2_graph_pass(R2Graph *g, const char *name, R2PassRun run, const int *reads, int nreads, const int *writes, const int *accesses, int nwrites);
void r2_graph_declare_read(R2Graph *g, int resource, int access);
int r2_graph_allocate(R2Renderer *r, R2Graph *g, int width, int height);   /* 1 when (re)allocated */
void r2_graph_execute(R2Renderer *r, R2Graph *g, WGPUCommandEncoder enc);
void r2_graph_after_submit(R2Renderer *r, R2Graph *g);
void r2_graph_free(R2Graph *g);
#define R2_RES(r, id) (&(r)->graph.resources[(id)].tex)

/* ---------------------------------------------------------------- the scene on the GPU (r2_scene.c) */
typedef struct {
    WGPUBindGroup group;
    WGPUBuffer uniforms;
    int alphaMode, doubleSided;
    int blended;                  /* drawn alpha-blended after the opaque (R2_SHADING_BLENDED) */
    int decal;                    /* a cut-out laid on another surface (cut_*, road paint, puddles): depth biased */
    int pendingTextures;          /* images still loading: rebuilt (bind group) when they land */
} R2GpuMaterial;

typedef struct {
    uint32_t firstIndex, indexCount;
    int material;
    uint32_t object;              /* the objects[] entry (0: the static world) */
    float lo[3], hi[3];
} R2Draw;

typedef struct {
    char path[512];
    R2Model model;
    WGPUBuffer vertices, indices;
    R2GpuMaterial *materials;
    R2Texture2 *images;           /* per (image, colour space): [image * 2 + srgb] */
    int ready;
    int tailLights;               /* a car body with tail-light materials (R2_SHADING_TAIL_LIGHT) */
} R2GpuModel;

typedef struct {
    float position[3]; float range;
    float radiance[3]; uint32_t kind;
    float direction[3]; float spotScale;
    float spotOffset; float radius; float pad0, near;   /* near: nearer than this it is no brighter (scene.wgsl falloff_near; 0: 10 cm) */
} R2GpuLight;   /* = common.wgsl Light (64 bytes) */

/* the game's own track (r2_track.c) */
enum { R2_MAX_TRACK_TEXTURES = 4096, R2_MAX_TRACK_BATCHES = 8192 };
typedef struct { R2Texture2 tex; WGPUBindGroup groups[6]; } R2TrackTexture;   /* groups by kind: 0-3 bit 0 cut out, bit 1 decal; 4 blended, 5 additive */
typedef struct { uint32_t first, count; int texture, kind, surface; float lo[3], hi[3]; } R2TrackBatch;   /* (surface 0: a game effect, never stood on) */

/* ---------------------------------------------------------------- the renderer */
/* a game tyre's wheel as render2 last settled it (r2_contact.c): how far let down, its aim, the step still easing out, the game's height
 * of the tyre over its road, the settle frame it was set in; its suspension's travel against its body (+ down) and the frame that was set */
typedef struct { float drop, target, ease, air; unsigned stamp; float travel; unsigned travelStamp; } R2TyreSettle;
/* a game car's body as render2 last tilted it onto its wheels (r2_contact.c): its plane's slope (drop over x and z) as drawn, how fast
 * that was turning (per frame: the tilt's easing), the frame */
typedef struct { float world[2], vel[2]; unsigned stamp; } R2BodyTilt;

struct R2Renderer {
    WGPUInstance instance;
    WGPUDevice device;
    WGPUQueue queue;
    R2Output out;
    int timestamps;               /* the device has timestamp-query */

    /* shared objects */
    WGPUSampler linearRepeat, linearClamp, shadowCompare, pointClamp;
    R2Texture2 white, flatNormal, black, blackCube, depthDummy;
    WGPUBindGroupLayout frameLayout, materialLayout, shadowPassLayout;
    WGPUPipelineLayout sceneLayout, shadowLayout;
    WGPUShaderModule sceneModule;
    WGPURenderPipeline shadowPipeline[2], capturePipeline[2];          /* [doubleSided] */
    WGPURenderPipeline prepassPipeline[4], forwardPipeline[4], blendPipeline[2], addPipeline;         /* [doubleSided + 2 * decal]: a decal's depth is biased toward the eye */
    WGPURenderPipeline mipPipelines[4];     /* rgba8unorm, rgba8unorm-srgb, rgba16float, ... (r2_gpu.c) */
    WGPUTextureFormat mipFormats[4];
    WGPUShaderModule mipModule;

    /* frame data */
    WGPUBuffer frameUniforms, lightBuffer, clusterRanges, clusterLights, clusterCounter, objectBuffer, shadowPassUniforms;
    WGPUBindGroup frameGroup, frameGroupShadow, frameGroupCapture, shadowPassGroup;
    int frameGroupsDirty;
    R2GpuLight lights[R2_MAX_LIGHTS]; int nlights;
    R2Texture2 shadowMap;
    R2Texture2 lightAtlas;            /* the lights' baked shadow faces (depth) */
    WGPUBuffer lightFaces;            /* per light x 6 faces: view-projection + tile (light_shadow.wgsl LightFace) */
    WGPUTextureView depthDummy2D;
    int lightShadowsBaked;
    WGPUTextureView shadowLayers[R2_CASCADES];

    /* environment */
    R2Texture2 sky;               /* equirect HDR */
    R2Texture2 lightmap;          /* GI (RGBM), 1x1 black until loaded */
    int hasLightmap;
    R2Texture2 brdfLut, lut3d;    /* the split-sum BRDF; the view transform (AgX) */
    float lutLogMin, lutLogMax; int lutSize;
    R2Texture2 probeRaw, probes;  /* captured radiance cubes, prefiltered cubes (cube arrays) */
    R2Texture2 probeDepth;
    float probePos[R2_MAX_PROBES][4]; int nprobes, probesCaptured;
    R2Texture2 probeImages[R2_MAX_PROBES]; int nprobeImages, probeImagesLoaded;   /* the export's own probes (equirect) */
    WGPURenderPipeline probeFacePipeline;
    float skyMean[3];
    float fog[4], fogBox[4], fogAlbedo[4];
    float moonDirection[3], moonIrradiance[3]; int hasMoon;

    /* scene and cars */
    R2GpuModel world;
    R2GpuModel cars[R2_MAX_CARS]; int ncarModels;
    R2Car carState[R2_MAX_CARS]; int ncars;
    R2GpuModel meshes[R2_MAX_MESHES]; int nmeshes;     /* the host's meshes (render2_mesh) */
    R2Part partState[R2_MAX_PARTS]; int nparts;
    R2GpuModel cardModel;                             /* a light card: a unit box, emission from its object (r2_cars.c) */
    int ncards; float cardColor[R2_MAX_CARS * R2_CAR_CARDS][4];   /* rgb, emission */
    float trackLightRecords[R2_MAX_TRACK_LIGHTS][6]; int ntrackLights;   /* the track's lamp glows' lights (render2_track_lights) */
    int nstaticLights;                                /* the scene's own lights; the cars' follow them each frame */
    /* the world's ground (upward-facing triangles) in 2 m cells over x, z: where the cars sit (r2_cars.c) */
    int groundBuilt, groundW, groundH; float groundX0, groundZ0;
    uint32_t *groundStart, *groundTris;
    float carLift[R2_MAX_CARS];                       /* each body's lift onto the rebuilt ground (metres), smoothed */
    float carContact[R2_MAX_CARS][3];                 /* render2_car_contacts: the lift, the body's lowest point after it, the ground under it */
    uint32_t *solidStart, *solidTris; int solidBuilt;    /* every world triangle but the level ground, same cells as the ground's */
    int clipEye, clipCar; float clipEyeAt[3], clipCarAt[3];
    float wheelRec[R2_MAX_WHEELS][R2_WHEEL_FLOATS]; int nwheels;   /* each wheel's contact with the visible ground this frame (r2_contact.c) */
    int wheelPart[R2_MAX_WHEELS];                                   /* its part (R2_OBJECT_PARTS + k) */
    float settleAt[R2_MAX_CARS][3], settleDrop[R2_MAX_CARS]; int nsettle;
    float wheelAt[R2_MAX_WHEELS][3], wheelDrop[R2_MAX_WHEELS]; int nwheelDrop;   /* last frame's wheels: where, how far each was let down */
    int wheelGame[R2_MAX_WHEELS];                                  /* each wheel's game tyre (an index into gameWheel; -1 none) */
    R2TyreSettle gameWheelState[R2_MAX_WHEELS]; unsigned settleFrame;
    R2BodyTilt bodyTilt[R2_MAX_WHEELS / 4];                         /* per game car: its body's tilt onto its wheels (r2_contact_settle) */   /* per game tyre: how its wheel was settled last (r2_contact_settle) */
    float gameWheel[R2_MAX_WHEELS][4]; int ngameWheels;           /* the game's tyres this frame (render2_game_wheels): contact point, height over the road */
    unsigned char *contactDecal; int contactDecalBuilt;            /* per world triangle: a decal (no depth fight with what it lies on) */
    int groundValid; float groundAt[3], groundGap;   /* the player's car: its body's bottom against the rebuilt ground under it (before the lift) */   /* this frame: the eye / the player's car inside the rebuilt street's solids */
    R2Texture2 overlay; int overlayOn;                 /* the host's 2D layer (render2_overlay_texture), this frame */
    R2TrackTexture trackTextures[R2_MAX_TRACK_TEXTURES]; int ntrackTextures;
    WGPUBuffer trackUniforms[6]; WGPUBindGroup trackUntextured[6];
    WGPUBuffer trackVertices; R2Vertex *trackCpu; int trackVertexCap, trackVertexCount;
    R2TrackBatch trackBatches[R2_MAX_TRACK_BATCHES]; int ntrackBatches;
    float objectModel[R2_MAX_OBJECTS][16], objectPrevModel[R2_MAX_OBJECTS][16];
    char sceneFolder[512];
    int pendingLoads, totalLoads;

    /* the frame graph and its passes (r2_passes.c) */
    R2Graph graph;
    int resDepth, resNormal, resMotion, resHdr, resSpecular, resAo, resReflection, resReflHistory[2], resLit, resTaa[2], resBloomDown, resBloomUp,
        resFroxelInject, resFroxel;
    int passShadow, passPrepass, passClusters, passAo, passForward, passFog, passReflect, passReflResolve, passComposite, passTaa, passBloom, passTonemap;
    WGPUBuffer aoParams, reflectParams, reflResolveParams, fogParams, taaParams, toneParams, bloomParams;
    WGPUComputePipeline clusterPipeline, aoPipeline, reflectPipeline, reflResolvePipeline, compositePipeline, taaPipeline, froxelInjectPipeline,
                        froxelIntegratePipeline, bloomDownPipeline, bloomUpPipeline, bloomFirstPipeline;
    WGPURenderPipeline tonemapPipeline, skyPipeline;
    WGPUShaderModule postModule;
    WGPUBindGroup passGroups[R2_MAX_PASSES][2];   /* per pass, per TAA parity */
    WGPUTextureView bloomDownViews[R2_BLOOM_LEVELS], bloomUpViews[R2_BLOOM_LEVELS];
    WGPUBindGroup bloomFirstGroup[2], bloomDownGroups[R2_BLOOM_LEVELS], bloomUpGroups[R2_BLOOM_LEVELS];
    int bloomLevels;
    WGPUComputePipeline brdfPipeline, prefilterPipeline;
    WGPURenderPipeline probeSkyPipeline;
    WGPUTextureView targetView;   /* this frame's output */

    /* camera and history */
    R2Camera camera;
    float view[16], proj[16], viewProj[16], unjittered[16], prevViewProj[16], invViewProj[16], invProj[16], invView[16];
    float jitter[2], prevJitter[2];
    float cascades[R2_CASCADES][16], cascadeSplits[4];
    uint32_t frameIndex;
    int historyValid;
    double time;

    /* settings (r2_settings.c) */
    float exposureEv, giScale, emissiveScale, fogDensity, fogSkyShare, bloomIntensity, specularIntensity, probeDiffuse,
          lightRadius, wetness, taaBlend, ssrMaxRoughness, lightThreshold, contrast, saturation, moonScale, skyScale, lightScale,
          aoRadius, aoStrength, reflectionResolve, trackLight, roadWet, trackGlow, trackLights, trackLightsNear, carFill, tailCards, carConform,
          contactShadow, contactSettle, contactTilt, contactTiltEase, contactLift, contactTravelUp, contactTravelDown, contactTravelRate, contactTravelRateGround,
          contactReach;
    float bloomThreshold, bloomAdd;
    float areaLightRadius;   /* an area light's emitter radius (m) for its specular (the export's spots from Blender's area lights); 0: light_radius */
    float streetFill;  /* the street's fill (W/m2 irradiance, warm white): the light a night street gets from what the scene does not model */
    float rawOutput;   /* 1: the output linear (no view transform: c^(1/2.2) after exposure), for measuring the HDR image against Cycles' passes */   /* Blender's glare (Bloom) where bloom_add > 0: highlights over the threshold, blurred, added */
    int debugView;
};

/* r2_scene.c */
void r2_scene_init(R2Renderer *r);
int r2_model_upload(R2Renderer *r, R2GpuModel *g);              /* the model's buffers, materials, image requests */
void r2_model_release(R2GpuModel *g);
void r2_draw_model(R2Renderer *r, WGPURenderPassEncoder pass, const R2GpuModel *g, uint32_t object, const float *cullViewProj,
                   int pipelineSet);   /* pipelineSet: 0 shadow, 1 prepass, 2 forward, 3 capture */

/* r2_cars.c: the cars' lights (cards, punctual lights) for this frame, after render2_set_cars */
void r2_cars_init(R2Renderer *r);
void r2_cars_frame(R2Renderer *r);
/* r2_contact.c */
void r2_contact_frame(R2Renderer *r);
void r2_contact_settle(R2Renderer *r);
int r2_contact_shadows(const R2Renderer *r, float info[4], float (*out)[4], int max);

/* r2_track.c */
void r2_track_init(R2Renderer *r);
void r2_track_draw(R2Renderer *r, WGPURenderPassEncoder pass, const float *cullViewProj, int pipelineSet);
/* the game's blended track draws (soft alpha over, additive glows), after everything opaque in the forward pass */
void r2_track_draw_blended(R2Renderer *r, WGPURenderPassEncoder pass, const float *cullViewProj);

/* r2_assets.c */
void r2_assets_load_scene(R2Renderer *r, const char *folder);
void r2_assets_load_car(R2Renderer *r, int index, const char *path);
void r2_build_lights(R2Renderer *r);

/* r2_passes.c */
/* the frame uniforms (common.wgsl Frame) for a view: the main camera (capture 0) or a probe face (capture 1) */
void r2_write_frame_uniforms(R2Renderer *r, const float view[16], const float proj[16], const float unjittered[16], int capture, int width, int height);
void r2_passes_init(R2Renderer *r);
void r2_passes_bind(R2Renderer *r);           /* after (re)allocation */
void r2_frame_uniforms(R2Renderer *r);
void r2_shadow_cascades(R2Renderer *r);
void r2_pass_params(R2Renderer *r);

/* r2_light_shadows.c */
void r2_light_shadows_bake(R2Renderer *r);

/* r2_probes.c */
void r2_probes_init(R2Renderer *r);
void r2_probes_capture(R2Renderer *r);
void r2_brdf_lut(R2Renderer *r);

/* r2_settings.c */
void r2_settings_defaults(R2Renderer *r);

/* the embedded shaders (r2_shaders.c) */
extern const char *const r2_wgsl_common, *const r2_wgsl_clusters, *const r2_wgsl_scene, *const r2_wgsl_mip, *const r2_wgsl_cluster,
    *const r2_wgsl_ao, *const r2_wgsl_reflect, *const r2_wgsl_fog, *const r2_wgsl_fog_inject, *const r2_wgsl_fog_integrate,
    *const r2_wgsl_composite, *const r2_wgsl_taa, *const r2_wgsl_bloom, *const r2_wgsl_tonemap, *const r2_wgsl_probe,
    *const r2_wgsl_probe_brdf, *const r2_wgsl_probe_prefilter, *const r2_wgsl_probe_sky, *const r2_wgsl_light_shadow, *const r2_wgsl_probe_face,
    *const r2_wgsl_reflect_resolve;

#endif
