/* render2/src/r2_gltf.h — glTF 2.0 into render2's CPU model: one vertex/index array (node transforms applied: the world is static),
 * primitives, PBR metallic-roughness materials, textures/images, KHR_lights_punctual lights.
 * Extensions read: KHR_materials_emissive_strength, KHR_lights_punctual, KHR_mesh_quantization (normalized and integer attributes),
 * KHR_texture_transform is not (none of our exports use it). Extras read: rhle_lightmap (the material's TEXCOORD_1 is the GI uv),
 * rhle_emit / emit (emissive strength from older exports), cut / rhle_cut (alpha cut out). */
#ifndef R2_GLTF_H
#define R2_GLTF_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    float position[3];
    float normal[3];
    float tangent[4];
    float uv0[2];
    float uv1[2];
} R2Vertex;   /* 56 bytes: the vertex buffer's layout (r2_scene.c) */

enum { R2_ALPHA_OPAQUE = 0, R2_ALPHA_MASK = 1, R2_ALPHA_BLEND = 2 };

typedef struct {
    char name[64];
    float baseColor[4];
    float metallic, roughness;
    float emissive[3];             /* emissiveFactor * KHR_materials_emissive_strength */
    float normalScale, occlusionStrength, alphaCutoff;
    int baseColorTexture, metallicRoughnessTexture, normalTexture, occlusionTexture, emissiveTexture;   /* -1: none */
    int alphaMode, doubleSided;
    int lightmapped;               /* extras.rhle_lightmap: TEXCOORD_1 samples the scene's GI lightmap */
    int road;                      /* a road surface (name road_*): the wetness mask applies */
    int noFill;                    /* the street's fill left off (the grass, the lawn's cards: their approved look; extras.r2_no_fill) */
    int decal;                     /* extras.r2_decal: laid on another surface at its height (rails in the road): depth biased like a cut_* decal */
    int paintImage;                /* extras.rhle_paint: a car's paint map (image index; -1 none): r, g, b the weights of the car's three paints */
    int shading;                   /* R2_SHADING_*: how the forward pass reads the material (scene.wgsl Material.flags.w) */
    int vertexColor;               /* its primitives carry COLOR_0 (in the vertices' tangent): the base colour is multiplied by it */
} R2Material;

/* Material.flags.w: 0 plain PBR, 1 car paint (a clear coat; set from paintImage), 2 a game wheel (metal and rubber by brightness),
 * 3 a car's light card (emission from its object), 4 a car body's tail-light material (lit by its object's brake and running lights),
 * 7 a blended host mesh (a car's sheen shell: alpha over what is behind), 6 the game's own track (r2_track.c: the shade in the tangent, the tile's wrap modes in uv1.x), 5 the start line's chequer (the export's start_check: a Blender checker node, which glTF cannot carry; drawn from its uv here) */
enum { R2_SHADING_PLAIN = 0, R2_SHADING_PAINT = 1, R2_SHADING_WHEEL = 2, R2_SHADING_LIGHT_CARD = 3, R2_SHADING_TAIL_LIGHT = 4,
       R2_SHADING_START_CHECK = 5, R2_SHADING_TRACK = 6, R2_SHADING_BLENDED = 7 };

typedef struct {
    int image;                     /* -1: none */
    int clampU, clampV;            /* sampler wrap modes (repeat unless the glTF sampler says clamp) */
} R2Texture;

typedef struct {
    char uri[256];                 /* relative to the glTF file's folder; empty when embedded */
    const uint8_t *bytes;          /* embedded (a bufferView of the GLB's binary chunk) */
    size_t length;
    char mime[32];
    uint8_t *rgba;                 /* or texels in memory (RGBA8, owned): a host's mesh (render2_mesh) */
    int width, height;
} R2Image;

enum { R2_LIGHT_DIRECTIONAL = 0, R2_LIGHT_POINT = 1, R2_LIGHT_SPOT = 2 };

typedef struct {
    char name[64];
    int type;
    float color[3];
    float intensity;               /* glTF units: candela (point, spot), lux (directional) */
    float range;                   /* 0: unlimited */
    float innerCone, outerCone;    /* spot, radians */
    float position[3];
    float direction[3];            /* where the light points (world) */
} R2Light;

typedef struct {
    uint32_t firstIndex, indexCount;
    int material;
    float lo[3], hi[3];            /* world bounds */
} R2Primitive;

typedef struct {
    R2Vertex *vertices; uint32_t nvertices;
    uint32_t *indices; uint32_t nindices;
    R2Primitive *primitives; int nprimitives;
    R2Material *materials; int nmaterials;
    R2Texture *textures; int ntextures;
    R2Image *images; int nimages;
    R2Light *lights; int nlights;
    float lo[3], hi[3];
    uint8_t *glbBinary;            /* a GLB's binary chunk (embedded images point into it) */
} R2Model;

/* a parsed glTF document waiting for its buffers */
typedef struct R2GltfDoc R2GltfDoc;

/* from a .gltf (JSON) or .glb file's bytes (a GLB holds its buffer: no other files needed); NULL + *error on failure */
R2GltfDoc *r2_gltf_parse(const uint8_t *bytes, size_t length, const char **error);
int r2_gltf_buffer_count(const R2GltfDoc *d);
const char *r2_gltf_buffer_uri(const R2GltfDoc *d, int i);        /* NULL: the GLB's own binary chunk (already present) */
void r2_gltf_set_buffer(R2GltfDoc *d, int i, uint8_t *bytes, size_t length);   /* takes ownership */
/* the model, once every buffer is set (the document is freed; 0 on success) */
int r2_gltf_build(R2GltfDoc *d, R2Model *out, const char **error);
void r2_gltf_free_doc(R2GltfDoc *d);
void r2_model_free(R2Model *m);

#endif
