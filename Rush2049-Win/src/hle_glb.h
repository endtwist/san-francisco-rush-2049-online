/* Rush2049-Win/src/hle_glb.h — the CPU half of the GLB model substitutes (port of the reader in
 * Rush2049-Mac/Sources/RenderHLE/RHLEModels.swift, RHLEModelLibrary.loadGLB): a minimal glTF 2.0 binary reader and the repaint of
 * repaintable car bodies. No GL here: hle_models.c uploads what this reads, one step at a time.
 *
 * What is read: the default scene's node hierarchy (matrix or TRS), the triangle primitives of its meshes (POSITION, NORMAL,
 * TEXCOORD_0, COLOR_0; float or normalized-integer accessors; u8 / u16 / u32 indices), each primitive's material (baseColorFactor,
 * baseColorTexture with its sampler, extras.rhle_draw, extras.rhle_n64_tile, extras.rhle_paint) and the asset's
 * extras.rhle_high_quality_only. Images are embedded (bufferView) or sibling PNG files (uri, relative to the GLB's folder).
 * Positions and normals are baked through the node transforms. Also TEXCOORD_1 and extras.rhle_emit / rhle_cut (the rebuilt
 * stretch, hle_rebuild.c). Presentation only. */
#ifndef RUSH_HLE_GLB_H
#define RUSH_HLE_GLB_H

#include <stddef.h>
#include <stdint.h>

/* the vertex of a model primitive: 12 floats (48 bytes), RHLEModelVertex */
typedef struct {
    float px, py, pz, nx, ny, nz, u, v, r, g, b, a;
} HleGlbVertex;

/* one texture a model needs: an image as it is, or a repaintable material's image recoloured by its paint map */
typedef struct {
    int image;              /* index in the GLB's images */
    char *paintMap;         /* the material's extras.rhle_paint (a PNG uri), or NULL */
} HleGlbTextureRef;

typedef struct {
    HleGlbVertex *vertices;
    int vertexCount;
    uint32_t *indices;      /* NULL: drawn unindexed */
    int indexCount;
    int texture;            /* index in HleGlbModel.textures, -1 = none (white) */
    int wrapS, wrapT;       /* 0 repeat, 1 mirror, 2 clamp */
    int linear;
    float factor[4];        /* baseColorFactor */
    int drawIndex;          /* extras.rhle_draw: the k-th draw of the call supplies the render state */
    int hasColor, hasNormal;
    int n64Tile;            /* extras.rhle_n64_tile: game-textured, drawn as the call's draw on that tile; -1 = own texture */
    int glass;              /* the material's name marks glass (WIND, WINS, BKWS, GLASS; RHLEEnvironmentScene.isGlass) */
    char *material;         /* the material's name (malloc'd), NULL none */
    float *uv1;             /* TEXCOORD_1 (2 floats a vertex, malloc'd), NULL none: the rebuilt stretch's lightmap uv (hle_rebuild.c) */
    float emit;             /* the material's extras.rhle_emit: an emissive surface's strength (hle_rebuild.c), 0 none */
    int cut;                /* the material's extras.rhle_cut: alpha cut out */
} HleGlbPrimitive;

typedef struct {
    HleGlbPrimitive *primitives;
    int nprimitives;
    HleGlbTextureRef *textures;
    int ntextures;
    int highQualityOnly;    /* asset extras.rhle_high_quality_only */
    /* kept for the texture steps: the file's bytes (embedded images) and its folder (sibling images) */
    unsigned char *file;
    size_t fileLen;
    const unsigned char *bin;
    size_t binLen;
    char *folder;
    /* image index -> (bufferView offset, length) in bin, or uri; filled by the reader */
    int nimages;
    char **imageUri;        /* NULL entry: embedded */
    size_t *imageOffset, *imageLength;
} HleGlbModel;

/* Read a GLB. 0 ok; on error *error names it (a static string) and the model is empty. */
int hle_glb_read(const char *path, HleGlbModel *out, const char **error);
void hle_glb_free(HleGlbModel *m);

/* The RGBA8 pixels of texture `t` of the model (malloc'd, *w x *h), NULL when unreadable. With `paint` (the three paint colours
 * as 0..1 RGB) a texture with a paint map is recoloured: base.rgb + w1 C1 + w2 C2 + w3 C3 (clamped), base alpha, where w1..w3
 * are the paint map's red, green and blue (RHLEModelLibrary.paintedPixels). A paint map whose size differs from the base: the
 * base as it is. */
unsigned char *hle_glb_texture_pixels(const HleGlbModel *m, int t, const float paint[3][3], int *w, int *h);

/* An RGBA5551 colour as 0..1 RGB (each 5-bit field / 31, as the renderer reads TLUT colours). */
void hle_glb_rgb5551(uint16_t c, float rgb[3]);

/* base.rgb + w1 C1 + w2 C2 + w3 C3, clamped, into `base` (w x h RGBA8); `map` the paint map of the same size. */
void hle_glb_repaint(unsigned char *base, const unsigned char *map, int w, int h, const float colors[3][3]);

#endif
