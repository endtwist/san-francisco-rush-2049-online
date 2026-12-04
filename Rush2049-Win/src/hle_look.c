/* Rush2049-Win/src/hle_look.c — the high-quality look on GL 3.3 / WebGL 2 (port of Rush2049-Mac/Sources/RenderHLE/RHLELook.swift and
 * RHLELookShaders.swift; view only: it reads the game's frame and camera, never writes game state).
 *
 * A race frame's 3D view is drawn in passes from the draw list (hle_renderer_encode with HleRenderer.pass):
 *   shadow  the cars' opaque and cut-out draws from the sun into a 2048² depth map around the player's car (day and dusk venues: the
 *           scenery's too, a wider map centred ahead of the car)
 *   scene   the 3D view, single sample, into HDR colour (RGBA16F; the game's additive light times a gain), normal (RGBA8), motion +
 *           material (RGBA16F) and depth targets; the vertex programs add the TAA jitter, the FOV kick and the shake, and the motion
 *           is each vertex's position now minus 1/60 s earlier from the game's own interpolation (hle.c), a GLB / smoothed call's
 *           own mean motion
 *   post    fullscreen fragment passes (Metal: compute kernels; the same steps and constants): wet-road reflections (half
 *           resolution), light (highlights, emissive texels, sun glow, shadows, reflections, height fog lit by the last frame's
 *           bloom), TAA, motion blur, bloom, tone map (highlights toward white, vignette, grain)
 *           The GL look has gone further than the Metal one (RHLELook.swift): the surface materials (hle_material.c), the emissive
 *           light, the lit haze, the reflectance floor and streaks, the scenery's shadows and the three moods are GL only so far.
 *   HUD     the tone-mapped image into the framebuffer that was bound, with the scene's depth (a HUD draw that compares depth sees the 3D
 *           view's, as without the look: the online version's name tags, game/render/name_tags.h), then every draw that is not the 3D view
 * GL conventions: textures rendered here have row 0 at the bottom, so every uv in the post passes is y up (the motion too); the shadow
 * map's uv is the light clip's xy * 0.5 + 0.5. WebGL 2 needs EXT_color_buffer_float (float targets) and EXT_float_blend (the scene's
 * blended draws); without them the look is off. */
#include "hle_internal.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT 0x140B
#endif
#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
#endif
#ifndef GL_DEPTH_COMPONENT32F
#define GL_DEPTH_COMPONENT32F 0x8CAC
#endif
#ifndef GL_TEXTURE_COMPARE_MODE
#define GL_TEXTURE_COMPARE_MODE 0x884C
#define GL_TEXTURE_COMPARE_FUNC 0x884D
#define GL_COMPARE_REF_TO_TEXTURE 0x884E
#endif
#ifndef GL_TIME_ELAPSED
#define GL_TIME_ELAPSED 0x88BF
#endif

enum { SHADOW_SIZE = 2048, BLOOM_LEVELS = 6, MAX_STAGES = 14 };
#define HLE_ICON_MAX_W 48.0f   /* the HUD's 3D icons: every vertex nearer than this (hle_reflect.c ICON_MAX_W) */
static const float SHADOW_HALF_EXTENT = 1600.0f;
static const float SCENERY_SHADOW_HALF_EXTENT = 2600.0f;   /* with the scenery (Venue.sceneryShadows): 2.5 world units a texel */
static const float SHADOW_AHEAD = 0.55f;
static const float FOV_KICK = 0.115f;          /* clip x / y scaled by 1 - kick at full boost */
static const float SHUTTER = 0.45f;            /* motion blur: the fraction of 1/60 s the shutter is open */
static const float BLUR_MAX_PIXELS = 44.0f;    /* the longest streak at 1440 lines */
/* motion blur by speed (the watched car's, the look's view-side input as for the shake): the shutter is SHUTTER at BLUR_SPEED_MID,
 * BLUR_SCALE_TOP times it from BLUR_SPEED_TOP up, BLUR_SCALE_STILL times it standing, linear between; eased per refresh (no pops) */
static const float BLUR_SPEED_MID = 120.0f, BLUR_SPEED_TOP = 220.0f;   /* world units a second: a race cruises at 170-220 */
static const float BLUR_SCALE_STILL = 0.6f, BLUR_SCALE_TOP = 1.4f;
static const float BLUR_SCALE_RATE = 2.0f;     /* per second: the eased scale covers this fraction of its gap */
enum { FLAG_SHADOWS = 1, FLAG_REFLECTIONS = 2, FLAG_FOG = 4, FLAG_TAA = 8, FLAG_MOTION = 16, FLAG_BLOOM = 32 };

float hle_look_view_margin(void) { return 1.0f / (1.0f - FOV_KICK) + 0.02f; }

/* ---- per-venue look (RHLELookVenue.preset) ----
 * Three moods from the tracks' own skies and vertex colours: DAY (TRACK 2 and the battle arenas: blue sky, clouds), DUSK (TRACK 1's
 * purple dusk, TRACK 3's and TRACK 5's sunsets) and NIGHT (TRACK 4's night city, TRACK 6's dark sky; the stunt arenas' black sky, dry).
 * Night: the emissive texels (hle_material.c) lifted into HDR for the bloom, haze lit by the lights (in-scattering), a wet mirror road
 * with streaked reflections. Day: the sun's shadows from the scenery too (not only the cars), a blue haze on distant towers. */
typedef struct {
    float sun[3], sunColor[3], sunGlow, fogColor[3], fogDensity, fogHeightFalloff, fogMax, wetness, shadowStrength, shadowTint[3];
    float skyExpand, lightGain, surfaceExpand, exposure, contrast, saturation, shadowGrade[3], highlightGrade[3];
    float bloomIntensity, bloomThreshold;
    float emissiveGain;      /* an emissive texel's light: its colour times 1 + this (HDR) */
    float scatter;           /* fog in-scattering: the blurred bright lights (the bloom's) added into the fog, times this */
    float reflAmount, reflRoughness, fresnelMax, wetDarken;   /* the wet road: mirror strength, normal jitter, Fresnel cap, darkening */
    float reflFloor;         /* the wet road's least reflectance (a film of water: the lights mirror even looking down at it) */
    int reflStretch;         /* the reflections' vertical blur step (half-resolution pixels): light streaks on wet asphalt */
    float highlightWhite;    /* how far the HDR highlights roll off toward white per channel (a neon tube's white core) */
    float vignette, grain;
    int sceneryShadows;      /* the sun's shadow map holds the scenery too (day and dusk: buildings, bridges, walls onto the road) */
} Venue;

static Venue venue_preset(int venue)
{
    Venue v = { { 0.40f, 0.70f, 0.35f }, { 1.0f, 0.92f, 0.78f }, 0, { 0.70f, 0.78f, 0.90f }, 1.0f / 140000, 1.0f / 1800, 0.10f, 0.25f,
                0.50f, { 0.78f, 0.86f, 1.0f }, 2.0f, 2.0f, 0.6f, 1.0f, 1.07f, 1.10f, { 0.98f, 1.0f, 1.03f }, { 1.03f, 1.0f, 0.96f },
                0.06f, 0.95f,
                0.25f, 0.0f, 0.75f, 0.06f, 0.65f, 0.2f, 0.0f, 1, 0.4f, 0.10f, 0.012f, 1 };
    if (venue == 0 || venue == 2 || venue == 4) {   /* DUSK: TRACK 1 (purple), TRACK 3 and TRACK 5 (orange): a low warm sun */
        v.sun[0] = 0.552f; v.sun[1] = 0.276f; v.sun[2] = 0.787f;
        v.sunColor[0] = 1.0f; v.sunColor[1] = 0.62f; v.sunColor[2] = 0.32f;
        v.sunGlow = 0.8f;
        v.fogColor[0] = 0.95f; v.fogColor[1] = 0.64f; v.fogColor[2] = 0.50f;
        if (venue == 0) { v.fogColor[0] = 0.62f; v.fogColor[1] = 0.45f; v.fogColor[2] = 0.70f; v.sunColor[2] = 0.45f; }
        v.fogDensity = 1.0f / 120000; v.fogMax = 0.14f;
        v.wetness = 0.55f;
        v.skyExpand = 2.3f;
        v.bloomIntensity = 0.08f; v.bloomThreshold = 0.9f;
        v.emissiveGain = 1.5f; v.scatter = 0.25f;
        v.shadowTint[0] = 0.72f; v.shadowTint[1] = 0.74f; v.shadowTint[2] = 1.0f;
    } else if (venue == 3 || venue == 5) {   /* NIGHT: TRACK 4 (night city, neon), TRACK 6 (a dark green sky); moonlight, a wet street */
        v.sun[0] = -0.3f; v.sun[1] = 0.5f; v.sun[2] = 0.4f;
        v.sunColor[0] = 0.55f; v.sunColor[1] = 0.62f; v.sunColor[2] = 0.85f;
        v.fogColor[0] = 0.10f; v.fogColor[1] = 0.12f; v.fogColor[2] = 0.22f;
        if (venue == 5) { v.fogColor[0] = 0.10f; v.fogColor[1] = 0.15f; v.fogColor[2] = 0.14f; }
        v.fogDensity = 1.0f / 30000; v.fogHeightFalloff = 1.0f / 900; v.fogMax = 0.32f;
        v.wetness = 1.0f;
        v.shadowStrength = 0.35f;
        v.skyExpand = 1.0f; v.lightGain = 2.6f; v.surfaceExpand = 1.6f;
        v.contrast = 1.08f; v.saturation = 1.12f;
        v.shadowGrade[0] = 0.96f; v.shadowGrade[1] = 1.0f; v.shadowGrade[2] = 1.06f;
        v.highlightGrade[0] = 1.04f; v.highlightGrade[1] = 1.0f; v.highlightGrade[2] = 0.95f;
        v.bloomIntensity = 0.14f; v.bloomThreshold = 0.75f;
        v.emissiveGain = 2.5f; v.scatter = 2.4f;
        v.reflAmount = 1.0f; v.reflRoughness = 0.03f; v.fresnelMax = 0.85f; v.wetDarken = 0.3f; v.reflStretch = 3; v.reflFloor = 0.3f;
        v.highlightWhite = 0.5f; v.vignette = 0.16f;
        v.sceneryShadows = 0;
    } else if (venue >= 6 && venue <= 13) {   /* DAY: the battle arenas, dry */
        v.wetness = 0.15f;
    } else if (venue >= 14 && venue <= 18) {  /* stunt arenas, obstacle course: dry, night skies (a dark fog), a high light */
        v.sun[0] = 0.35f; v.sun[1] = 0.8f; v.sun[2] = 0.3f;
        v.fogColor[0] = 0.08f; v.fogColor[1] = 0.10f; v.fogColor[2] = 0.16f;
        v.fogMax = 0.04f;
        v.wetness = 0.1f;
        v.emissiveGain = 2.0f; v.scatter = 0.3f;
    }
    return v;
}

/* ---- 4 x 4 matrices: column-major (GL / simd), m[col * 4 + row] ---- */
static void m4_rows(float m[16], const float r[4][4]) { for (int c = 0; c < 4; c++) for (int k = 0; k < 4; k++) m[c * 4 + k] = r[k][c]; }
static void m4_mul(const float a[16], const float b[16], float out[16])
{
    float t[16];
    for (int c = 0; c < 4; c++)
        for (int k = 0; k < 4; k++) {
            float s = 0;
            for (int j = 0; j < 4; j++) s += a[j * 4 + k] * b[c * 4 + j];
            t[c * 4 + k] = s;
        }
    memcpy(out, t, sizeof t);
}
static void m4_vec(const float m[16], const float v[4], float out[4])
{
    for (int k = 0; k < 4; k++) out[k] = m[k] * v[0] + m[4 + k] * v[1] + m[8 + k] * v[2] + m[12 + k] * v[3];
}
static int m4_inverse(const float m[16], float out[16])
{
    double a[4][8];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { a[r][c] = m[c * 4 + r]; a[r][c + 4] = r == c; }
    for (int c = 0; c < 4; c++) {
        int piv = c;
        for (int r = c; r < 4; r++) if (fabs(a[r][c]) > fabs(a[piv][c])) piv = r;
        if (fabs(a[piv][c]) < 1e-20) return 0;
        for (int k = 0; k < 8; k++) { double t = a[c][k]; a[c][k] = a[piv][k]; a[piv][k] = t; }
        for (int r = 0; r < 4; r++) if (r != c) {
            double f = a[r][c] / a[c][c];
            for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[c * 4 + r] = (float)(a[r][c + 4] / a[r][r]);
    return 1;
}
static float v3_dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void v3_cross(const float a[3], const float b[3], float o[3])
{
    o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0];
}
static void v3_normalize(float v[3]) { float l = sqrtf(v3_dot(v, v)); if (l > 0) { v[0] /= l; v[1] /= l; v[2] /= l; } }
static float vf(const uint8_t *verts, int v, int k) { float x; memcpy(&x, verts + (size_t)v * HLE_VERTEX_STRIDE + (size_t)k * 4, 4); return x; }

/* ---- GL objects ---- */
typedef struct { GLuint tex, fbo; int w, h; } Target;

enum {
    POST_SSR, POST_BLUR, POST_LIGHT, POST_TAA, POST_MOTION, POST_PREFILTER, POST_DOWN, POST_UP, POST_TONEMAP, POST_IMAGE, POST_COUNT
};
static const char *post_names[POST_COUNT] = { "SSR", "BLUR", "LIGHT", "TAA", "MOTION", "PREFILTER", "DOWN", "UP", "TONEMAP", "IMAGE" };

/* the post-processing uniforms (std140, binding 1): RHLELookShaders RHLELookU */
typedef struct {
    float vp[16], invVp[16], lightVp[16];
    float size[4], sunDir[4], sunScreen[4], sunColor[4], fogA[4], fogColor[4], shadowP[4], shadowTint[4], ssrP[4], hdrP[4], bloomP[4];
    float gradeP[4], gradeShadow[4], gradeHigh[4], taaP[4], mbP[4];
    float emiP[4];      /* emissive gain, Fresnel cap, wet darkening, reflectance floor */
    float scatterP[4];  /* fog in-scattering, vignette, grain, highlights to white */
    int32_t flags[4];
    float misc[4];
    float relToTrack[16];   /* the dressing's road material (hle_dress.c): draw list -> game world */
    float roadP[4];         /* segments, tile (feet), puddles, albedo detail */
    float roadBox[HLE_DRESS_MAX_ROAD][4], roadDir[HLE_DRESS_MAX_ROAD][4];
    float lightP[HLE_DRESS_MAX_LIGHTS][4], lightC[HLE_DRESS_MAX_LIGHTS][4];   /* the dressing's lights: position + reach, colour */
} LookU;

struct HleLook {
    GLuint post[POST_COUNT];
    GLint dirLoc;                       /* POST_BLUR's u_dir */
    GLuint ubo, emptyVao, prevVbo;
    Target color, normal, motion, depthTex;   /* the scene targets share one framebuffer (color.fbo) */
    Target shadow;                      /* depth only */
    Target refl, reflB, hdrA, hdrB, hist[2], bloom[BLOOM_LEVELS], bloomUp[BLOOM_LEVELS], output;
    int W, H;
    int historyValid;
    /* frame analysis (per frame serial) */
    uint64_t analysed;
    int views;                          /* 3D views of the frame (split screen: their scissors); the camera's effects need one */
    unsigned char *scene, *hidden, *carCall;
    int sceneCap, callCap;
    float (*callMotion)[2];
    /* the view kick */
    float boostLevel, lastSpeed;
    double boostHold;
    float blurScale;                    /* the eased motion blur scale by speed (blur_speed_scale); 0 before the first refresh */
    int frameNumber;
    int trace, timing;
    GLuint queries[2][MAX_STAGES];      /* GL_TIME_ELAPSED per stage, two frames' worth (WebGL hands a result over a frame later) */
    const char *queryNames[2][MAX_STAGES];
    int queryCount[2], queryFrame;
    int hasTimer;
    HleDress *dress;                    /* the scenery dressing (hle_dress.c); NULL: RUSH_DRESS=0 */
    HleRebuild *rebuild;                /* the rebuilt stretch (hle_rebuild.c); NULL: RUSH_REBUILD=0 */
    float placeScale, placeOffset;      /* the last frame's screen placement of the 3D view (when the sky has not placed it) */
};

static const char *post_common =
"layout(std140) uniform LookU {\n"
"    mat4 vp, invVp, lightVp;\n"
"    vec4 size, sunDir, sunScreen, sunColor, fogA, fogColor, shadowP, shadowTint, ssrP, hdrP, bloomP, gradeP, gradeShadow, gradeHigh,\n"
"         taaP, mbP, emiP, scatterP;\n"
"    ivec4 flags;\n"
"    vec4 misc;\n"
"    mat4 relToTrack;\n"
"    vec4 roadP, roadBox[8], roadDir[8], lightP[12], lightC[12];\n"
"} u;\n"
"uniform sampler2D t_road;\n"
"const int F_SHADOWS = 1, F_SSR = 2, F_FOG = 4, F_TAA = 8, F_MOTION = 16, F_BLOOM = 32;\n"
"out vec4 o_color;\n"
"vec3 look_linear(vec3 c) { return pow(clamp(c, 0.0, 1.0), vec3(2.2)) + max(c - 1.0, 0.0); }\n"
"vec3 look_gamma(vec3 c) { return pow(max(c, 0.0), vec3(1.0 / 2.2)); }\n"
"float look_luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }\n"
"float look_max3(vec3 c) { return max(c.r, max(c.g, c.b)); }\n"
"float look_hash(uvec2 p, uint s) {\n"
"    uint h = p.x * 1973u + p.y * 9277u + s * 26699u + 0x9E37u;\n"
"    h = (h ^ (h >> 13)) * 0x5bd1e995u; h ^= h >> 15; h *= 0x27d4eb2du; h ^= h >> 16;\n"
"    return float(h & 0xFFFFFFu) / 16777216.0;\n"
"}\n"
"vec2 look_uv(vec4 c) { return c.xy / c.w * 0.5 + 0.5; }\n"
"bool look_onscreen(vec2 uv) { return all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0))); }\n"
"vec3 look_world(vec2 uv, float depth, out float clipW) {\n"
"    vec4 h = u.invVp * vec4(uv * 2.0 - 1.0, depth, 1.0);\n"
"    clipW = 1.0 / h.w;\n"
"    return h.xyz / h.w;\n"
"}\n"
"float look_clip_w(vec2 uv, float depth) {\n"
"    vec4 r = vec4(u.invVp[0].w, u.invVp[1].w, u.invVp[2].w, u.invVp[3].w);\n"
"    return 1.0 / dot(r, vec4(uv * 2.0 - 1.0, depth, 1.0));\n"
"}\n"
"// the scene's material (hle_shaders.c): a road texture (hle_material.c) is 2.05, an emissive texel 2.1 + 0.35 * its glow\n"
"bool look_road(float mat) { return abs(mat - 2.05) < 0.02; }\n"
"// a rebuilt road's wetness (hle_rebuild.c: 2.03 dry .. 2.07 a puddle); the N64 road's 2.05 is half wet\n"
"float look_wetf(float mat) { return clamp((mat - 2.03) / 0.04, 0.0, 1.0); }\n"
"float look_glow(float mat) { return mat > 2.09 && mat < 2.5 ? clamp((mat - 2.1) / 0.35, 0.0, 1.0) : 0.0; }\n"
"// the dressed road's wet asphalt (hle_dress.c): how much of p is in a road segment (zone), and the material there: r albedo detail,\n"
"// g roughness, b / a normal x / y; puddles where a far coarser sample of the roughness is low\n"
"vec4 look_road_tex(vec3 p, out float zone, out float puddle) {\n"
"    zone = 0.0; puddle = 0.0;\n"
"    if (u.roadP.x < 0.5) return vec4(0.5, 0.5, 0.5, 0.5);\n"
"    vec3 t = (u.relToTrack * vec4(p, 1.0)).xyz;\n"
"    for (int i = 0; i < 8; i++) {\n"
"        if (float(i) >= u.roadP.x) break;\n"
"        vec2 d = t.xz - u.roadBox[i].xy, ax = u.roadDir[i].xy;\n"
"        float a = abs(dot(d, ax)), b = abs(dot(d, vec2(-ax.y, ax.x)));\n"
"        zone = max(zone, (1.0 - smoothstep(u.roadBox[i].z - 40.0, u.roadBox[i].z, a)) * (1.0 - smoothstep(u.roadBox[i].w * 0.8, u.roadBox[i].w, b)));\n"
"    }\n"
"    if (zone <= 0.0) return vec4(0.5, 0.5, 0.5, 0.5);\n"
"    puddle = 1.0 - smoothstep(0.42, 0.58, texture(t_road, t.xz / (u.roadP.y * 5.3) + 0.37).g);\n"
"    return texture(t_road, t.xz / u.roadP.y);\n"
"}\n"
"float look_wet(vec3 n, vec3 sceneGamma, float mat) {\n"
"    float up = smoothstep(0.82, 0.95, n.y);\n"
"    if (look_road(mat)) return up * u.ssrP.w * (0.2 + 0.8 * look_wetf(mat));\n"
"    float mx = look_max3(sceneGamma), mn = min(sceneGamma.r, min(sceneGamma.g, sceneGamma.b));\n"
"    float sat = (mx - mn) / max(mx, 1e-3);\n"
"    return up * (1.0 - smoothstep(0.16, 0.40, sat)) * (1.0 - smoothstep(0.72, 0.95, mx)) * u.ssrP.w;\n"
"}\n";

static const char *post_vs =
"void main() { vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";

static const char *post_main[POST_COUNT] = {
/* POST_SSR: wet road reflections, half resolution */
"uniform sampler2D t_scene, t_depth, t_normal, t_motion;\n"
"uniform samplerCube t_env;\n"
"void main() {\n"
"    ivec2 id = ivec2(gl_FragCoord.xy);\n"
"    ivec2 fid = min(id * 2, ivec2(u.size.xy) - 1);\n"
"    float mat = texelFetch(t_motion, fid, 0).z;\n"
"    float d = texelFetch(t_depth, fid, 0).r;\n"
"    if (mat < 1.5 || mat > 2.5 || d >= 1.0) { o_color = vec4(0.0); return; }\n"
"    vec3 n = normalize(texelFetch(t_normal, fid, 0).xyz * 2.0 - 1.0);\n"
"    float wet = look_wet(n, texelFetch(t_scene, fid, 0).rgb, mat);\n"
"    vec2 uv = (vec2(fid) + 0.5) * u.size.zw;\n"
"    float pw;\n"
"    vec3 p = look_world(uv, d, pw);\n"
"    float zone, puddle;\n"
"    vec4 rt = look_road_tex(p, zone, puddle);\n"
"    float up = smoothstep(0.82, 0.95, n.y);\n"
"    wet = mix(wet, u.ssrP.w * up * (0.6 + 0.4 * puddle), zone);\n"
"    if (wet < 0.01) { o_color = vec4(0.0); return; }\n"
"    vec3 v = normalize(p);\n"
"    uint fr = uint(u.misc.x);\n"
"    float h1 = look_hash(uvec2(id), 11u + fr * 7u), h2 = look_hash(uvec2(id), 13u + fr * 5u), h3 = look_hash(uvec2(id), 17u + fr * 3u);\n"
"    vec3 t = normalize(cross(n, abs(n.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0))), b = cross(n, t);\n"
"    float rough = u.ssrP.y * mix(1.0, (0.4 + 1.6 * rt.g) * (1.0 - puddle), zone) * (look_road(mat) ? mix(2.2, 0.2, look_wetf(mat)) : 1.0);\n"
"    vec3 nm = n + zone * (1.0 - puddle) * 0.35 * ((rt.b * 2.0 - 1.0) * t + (rt.a * 2.0 - 1.0) * b);\n"
"    vec3 nr = normalize(nm + rough * ((h1 * 2.0 - 1.0) * t + (h2 * 2.0 - 1.0) * b));\n"
"    vec3 rd = reflect(v, nr);\n"
"    if (dot(rd, n) < 0.02) rd = normalize(rd + n * (0.02 - dot(rd, n)));\n"
"    float stepLen = max(length(p) * 0.03, 16.0);\n"
"    vec3 o = p + n * 2.0;\n"
"    float tr = stepLen * (0.3 + h3);\n"
"    bool hit = false; vec2 huv = vec2(0.0);\n"
"    for (int i = 0; i < 32; i++) {\n"
"        vec4 c = u.vp * vec4(o + rd * tr, 1.0);\n"
"        if (c.w <= 1.0) break;\n"
"        vec2 q = look_uv(c);\n"
"        if (!look_onscreen(q)) break;\n"
"        float qd = texture(t_depth, q).r;\n"
"        if (qd < 1.0) {\n"
"            float gap = c.w - look_clip_w(q, qd);\n"
"            if (gap > 0.0 && gap < max(stepLen * 2.5, tr * 0.08)) { hit = true; huv = q; break; }\n"
"        }\n"
"        tr += stepLen; stepLen *= 1.1;\n"
"        if (tr > u.ssrP.z) break;\n"
"    }\n"
"    vec4 e = textureLod(t_env, rd, 2.0);\n"
"    vec3 col = mix(u.fogColor.rgb, look_linear(e.rgb / max(e.a, 1e-3)), smoothstep(0.0, 0.6, e.a));\n"
"    if (hit) {\n"
"        float fade = smoothstep(0.0, 0.08, min(huv.x, 1.0 - huv.x)) * smoothstep(0.0, 0.08, min(huv.y, 1.0 - huv.y));\n"
"        float hg = look_glow(texelFetch(t_motion, ivec2(huv * u.size.xy), 0).z);\n"   /* a lit window / neon mirrored as bright as it is */
"        col = mix(col, look_linear(texture(t_scene, huv).rgb) * (1.0 + u.emiP.x * hg), fade);\n"
"    }\n"
"    o_color = vec4(min(col, 16.0), wet);\n"
"}\n",
/* POST_BLUR: 5 taps along u_dir */
"uniform sampler2D t_src;\n"
"uniform vec2 u_dir;\n"
"void main() {\n"
"    ivec2 id = ivec2(gl_FragCoord.xy), lim = textureSize(t_src, 0) - 1, dir = ivec2(u_dir);\n"
"    vec4 s = texelFetch(t_src, id, 0) * 0.4;\n"
"    s += (texelFetch(t_src, clamp(id + dir * 2, ivec2(0), lim), 0) + texelFetch(t_src, clamp(id - dir * 2, ivec2(0), lim), 0)) * 0.2;\n"
"    s += (texelFetch(t_src, clamp(id + dir * 4, ivec2(0), lim), 0) + texelFetch(t_src, clamp(id - dir * 4, ivec2(0), lim), 0)) * 0.1;\n"
"    o_color = s;\n"
"}\n",
/* POST_LIGHT */
"uniform sampler2D t_scene, t_depth, t_normal, t_motion, t_refl, t_scatter;\n"
"uniform highp sampler2DShadow t_shadow;\n"
"void main() {\n"
"    ivec2 id = ivec2(gl_FragCoord.xy);\n"
"    int fl = u.flags.x;\n"
"    vec4 sc = texelFetch(t_scene, id, 0);\n"
"    vec3 c = look_linear(sc.rgb);\n"
"    float mat = texelFetch(t_motion, id, 0).z;\n"
"    float d = texelFetch(t_depth, id, 0).r;\n"
"    bool geo = mat > 0.5 && mat < 2.5 && d < 1.0;\n"
"    vec2 uv = gl_FragCoord.xy * u.size.zw;\n"
"    float m = look_max3(min(sc.rgb, 1.0));\n"
"    float k = smoothstep(0.6, 1.0, m);\n"
"    c *= 1.0 + (geo ? u.hdrP.z : u.hdrP.x) * k * k;\n"
"    if (!geo && u.sunColor.w > 0.0 && u.sunScreen.z > 0.5) {\n"
"        vec2 asp = vec2(u.size.x * u.size.w, 1.0);\n"
"        float d2 = dot((uv - u.sunScreen.xy) * asp, (uv - u.sunScreen.xy) * asp);\n"
"        c += u.sunColor.rgb * u.sunColor.w * (2.0 * exp(-d2 * 9000.0) + 0.35 * exp(-d2 * 300.0) + 0.08 * exp(-d2 * 25.0));\n"
"    }\n"
"    if (geo) {\n"
"        float pw;\n"
"        vec3 p = look_world(uv, d, pw);\n"
"        vec3 n = normalize(texelFetch(t_normal, id, 0).xyz * 2.0 - 1.0);\n"
"        bool car = mat < 1.5;\n"
"        vec3 emit = c * (u.emiP.x * look_glow(mat));\n"   /* emissive: its own light, kept out of the shadows and the wet darkening */
"        if ((fl & F_SHADOWS) != 0 && !car) {\n"
"            float ndl = dot(n, u.sunDir.xyz);\n"
"            vec4 lp = u.lightVp * vec4(p + n * u.shadowP.y, 1.0);\n"
"            vec2 suv = lp.xy * 0.5 + 0.5;\n"
"            if (look_onscreen(suv) && lp.z < 1.0 && lp.z > 0.0) {\n"
"                float lit = 0.0;\n"
"                for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++)\n"
"                    lit += texture(t_shadow, vec3(suv + vec2(dx, dy) * u.shadowP.z, lp.z));\n"
"                lit /= 9.0;\n"
"                float edge = smoothstep(0.0, 0.1, min(min(suv.x, 1.0 - suv.x), min(suv.y, 1.0 - suv.y)));\n"
"                float occl = (1.0 - lit) * smoothstep(0.0, 0.06, ndl) * edge;\n"
"                c *= mix(vec3(1.0), u.shadowTint.rgb * (1.0 - u.shadowP.x), occl);\n"
"            }\n"
"        }\n"
"        if ((fl & F_SSR) != 0 && !car) {\n"
"            vec4 r = texture(t_refl, uv);\n"
"            float wet = look_wet(n, sc.rgb, mat);\n"
"            float zone, puddle;\n"
"            vec4 rt = look_road_tex(p, zone, puddle);\n"
"            float up = smoothstep(0.82, 0.95, n.y);\n"
"            if (zone > 0.0 && (wet > 0.01 || look_road(mat))) {\n"   /* the dressed road: the asphalt's detail, puddles mirror more */
"                c *= mix(1.0, (0.45 + 1.4 * rt.r) * (1.0 - 0.35 * puddle), u.roadP.w * zone * up);\n"
"                wet = mix(wet, u.ssrP.w * up * (0.6 + 0.4 * puddle), zone);\n"
"            }\n"
"            if (wet > 0.01) {\n"
"                vec3 v = normalize(p);\n"
"                float f = clamp(0.04 + 0.96 * pow(1.0 - clamp(-dot(n, v), 0.0, 1.0), 5.0), u.emiP.w * (1.0 + zone * (puddle - 0.4)), u.emiP.y);\n"
"                float amount = f * wet * u.ssrP.x * clamp(r.a / max(wet, 1e-3), 0.0, 1.0);\n"
"                c *= 1.0 - u.emiP.z * wet;\n"
"                c = mix(c, r.rgb, amount);\n"
"            }\n"
"        }\n"
"        c += emit;\n"
"        if (car && u.misc.z > 0.5) {\n"   /* the rebuilt stretch: a car takes the light of the lamps and signs around it (the blurred bright lights, the bloom's) */
"            vec3 around = min(texture(t_scatter, uv).rgb, vec3(3.0));\n"
"            c += around * clamp(c * 2.5 + 0.04, 0.0, 0.6) * 0.9;\n"
"        }\n"
"        for (int i = 0; i < 12; i++) {\n"   /* the dressing's signs and shop windows light the walls, the sidewalk and the wet road near them */
"            if (float(i) >= u.misc.y) break;\n"
"            vec3 l = u.lightP[i].xyz - p;\n"
"            float dl = length(l), r = u.lightP[i].w;\n"
"            if (dl >= r) continue;\n"
"            float att = (1.0 - dl / r); att *= att / (1.0 + dl * dl / (r * r * 0.04));\n"
"            float ndl = max(dot(n, l / max(dl, 1e-3)), 0.0) * 0.8 + 0.2;\n"
"            vec3 albedo = car ? vec3(0.15) : clamp(c * 2.5, vec3(0.06), vec3(0.6));\n"
"            c += u.lightC[i].rgb * att * ndl * albedo;\n"
"        }\n"
"        if ((fl & F_FOG) != 0) {\n"
"            float dist = length(p);\n"
"            vec3 v = p / max(dist, 1e-3);\n"
"            float dy = v.y * dist * u.fogA.y;\n"
"            float g = abs(dy) > 1e-3 ? (1.0 - exp(-dy)) / dy : 1.0;\n"
"            float amount = min(1.0 - exp(-u.fogA.x * dist * g), u.fogA.w);\n"
"            float sunAmt = pow(clamp(dot(v, u.sunDir.xyz), 0.0, 1.0), 6.0);\n"
"            vec3 lit = min(texture(t_scatter, uv).rgb * (u.scatterP.x * 0.25), vec3(1.5));\n"   /* the haze lit by the bright lights around (last frame's bloom) */
"            c = mix(c, mix(u.fogColor.rgb, u.sunColor.rgb, sunAmt * 0.4) + lit, amount);\n"
"        }\n"
"    } else if (d >= 1.0 && u.misc.z > 0.5) {\n"   /* the rebuilt stretch's sky (tools/rebuild/build.py build_world): the city's glow at the horizon to blue-violet overhead */
"        float pw2;\n"
"        vec3 dir = normalize(look_world(uv, 0.99999, pw2));\n"
"        float z = dir.y;\n"
"        vec3 sky = mix(vec3(0.16, 0.06, 0.09), vec3(0.07, 0.035, 0.12), smoothstep(0.47, 0.53, z));\n"
"        sky = mix(sky, vec3(0.02, 0.03, 0.10), smoothstep(0.53, 0.62, z));\n"
"        sky = mix(sky, vec3(0.008, 0.012, 0.05), smoothstep(0.62, 0.8, z));\n"
"        sky = mix(vec3(0.16, 0.06, 0.09), sky, smoothstep(0.0, 0.47, z)) * 1.6;\n"
"        c = sky + min(texture(t_scatter, uv).rgb * (u.scatterP.x * 0.25), vec3(1.5)) * u.fogA.w;\n"
"    } else if ((fl & F_FOG) != 0 && d >= 1.0) {\n"   /* the sky: the haze in front of it */
"        c += min(texture(t_scatter, uv).rgb * (u.scatterP.x * 0.25), vec3(1.5)) * u.fogA.w;\n"
"    }\n"
"    o_color = vec4(c, 1.0);\n"
"}\n",
/* POST_TAA */
"uniform sampler2D t_src, t_hist, t_motion, t_depth;\n"
"vec3 look_ycocg(vec3 c) { return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b); }\n"
"vec3 look_rgb(vec3 y) { return vec3(y.x + y.y - y.z, y.x + y.z, y.x - y.y - y.z); }\n"
"vec3 look_w(vec3 c) { return c / (1.0 + look_luma(c)); }\n"
"vec3 look_unw(vec3 c) { return c / max(1.0 - look_luma(c), 1e-3); }\n"
"vec3 look_catmull_rom(vec2 uv, vec2 size) {\n"
"    vec2 pos = uv * size, c = floor(pos - 0.5) + 0.5, f = pos - c;\n"
"    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
"    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);\n"
"    vec2 w12 = w1 + w2, t12 = (c + w2 / w12) / size, t0 = (c - 1.0) / size, t3 = (c + 2.0) / size;\n"
"    vec3 r = texture(t_hist, vec2(t12.x, t0.y)).rgb * (w12.x * w0.y) + texture(t_hist, vec2(t0.x, t12.y)).rgb * (w0.x * w12.y)\n"
"           + texture(t_hist, t12).rgb * (w12.x * w12.y) + texture(t_hist, vec2(t3.x, t12.y)).rgb * (w3.x * w12.y)\n"
"           + texture(t_hist, vec2(t12.x, t3.y)).rgb * (w12.x * w3.y);\n"
"    float wsum = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;\n"
"    return max(r / wsum, 0.0);\n"
"}\n"
"void main() {\n"
"    ivec2 id = ivec2(gl_FragCoord.xy), lim = ivec2(u.size.xy) - 1;\n"
"    vec3 c = texelFetch(t_src, id, 0).rgb;\n"
"    if (u.taaP.z < 0.5) { o_color = vec4(c, 1.0); return; }\n"
"    vec3 m1 = vec3(0.0), m2 = vec3(0.0);\n"
"    float best = 2.0; ivec2 at = id;\n"
"    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {\n"
"        ivec2 q = clamp(id + ivec2(dx, dy), ivec2(0), lim);\n"
"        vec3 s = look_ycocg(look_w(texelFetch(t_src, q, 0).rgb));\n"
"        m1 += s; m2 += s * s;\n"
"        float d = texelFetch(t_depth, q, 0).r;\n"
"        if (d < best) { best = d; at = q; }\n"
"    }\n"
"    m1 /= 9.0; m2 /= 9.0;\n"
"    vec3 sigma = sqrt(max(m2 - m1 * m1, 0.0));\n"
"    vec2 uv = gl_FragCoord.xy * u.size.zw;\n"
"    vec2 mv = texelFetch(t_motion, at, 0).xy * u.taaP.y;\n"
"    vec2 prev = uv - mv;\n"
"    if (!look_onscreen(prev)) { o_color = vec4(c, 1.0); return; }\n"
"    vec3 h = look_ycocg(look_w(look_catmull_rom(prev, u.size.xy)));\n"
"    vec3 lo = m1 - 1.1 * sigma, hi = m1 + 1.1 * sigma;\n"
"    vec3 centre = 0.5 * (hi + lo), ext = 0.5 * (hi - lo) + 1e-4;\n"
"    vec3 off = h - centre;\n"
"    vec3 ts = abs(off / ext);\n"
"    float mx = max(ts.x, max(ts.y, ts.z));\n"
"    if (mx > 1.0) h = centre + off / mx;\n"
"    float feedback = mix(u.taaP.x, 0.75, clamp(length(mv * u.size.xy) / 40.0, 0.0, 1.0));\n"
"    o_color = vec4(look_unw(mix(look_w(c), look_rgb(h), feedback)), 1.0);\n"
"}\n",
/* POST_MOTION */
"uniform sampler2D t_src, t_motion;\n"
"void main() {\n"
"    ivec2 id = ivec2(gl_FragCoord.xy), lim = ivec2(u.size.xy) - 1;\n"
"    vec2 uv = gl_FragCoord.xy * u.size.zw;\n"
"    vec4 mc = texelFetch(t_motion, id, 0);\n"
"    vec3 c = texelFetch(t_src, id, 0).rgb;\n"
"    vec2 vel = mc.xy * u.size.xy * u.mbP.x;\n"
"    float len = length(vel);\n"
"    if (len > u.mbP.y) { vel *= u.mbP.y / len; len = u.mbP.y; }\n"
"    if (len < 0.75) { o_color = vec4(c, 1.0); return; }\n"
"    bool centreCar = mc.z > 0.5 && mc.z < 1.5;\n"
"    float j = look_hash(uvec2(id), uint(u.misc.x) + 31u);\n"
"    vec3 acc = vec3(0.0); float ws = 0.0;\n"
"    for (int i = 0; i < 12; i++) {\n"
"        float t = (float(i) + j) / 12.0 - 0.5;\n"
"        vec2 s = uv + vel * t * u.size.zw;\n"
"        vec4 ms = texelFetch(t_motion, clamp(ivec2(s * u.size.xy), ivec2(0), lim), 0);\n"
"        bool sampleCar = ms.z > 0.5 && ms.z < 1.5;\n"
"        float w = (sampleCar && !centreCar && length(ms.xy * u.size.xy * u.mbP.x) < len * 0.5) ? 0.0 : 1.0;\n"
"        acc += texture(t_src, s).rgb * w; ws += w;\n"
"    }\n"
"    o_color = vec4(ws > 0.0 ? acc / ws : c, 1.0);\n"
"}\n",
/* POST_PREFILTER */
"uniform sampler2D t_src;\n"
"void main() {\n"
"    vec2 uv = gl_FragCoord.xy / vec2(textureSize(t_src, 0) / 2);\n"
"    vec2 tx = 1.0 / vec2(textureSize(t_src, 0));\n"
"    vec3 c = (texture(t_src, uv + vec2(-tx.x, -tx.y)).rgb + texture(t_src, uv + vec2(tx.x, -tx.y)).rgb\n"
"            + texture(t_src, uv + vec2(-tx.x, tx.y)).rgb + texture(t_src, uv + vec2(tx.x, tx.y)).rgb) * 0.25;\n"
"    c = min(c, 40.0);\n"
"    float br = look_max3(c), T = u.bloomP.x, K = T * u.bloomP.y;\n"
"    float rq = clamp(br - T + K, 0.0, 2.0 * K);\n"
"    rq = rq * rq / (4.0 * K + 1e-4);\n"
"    o_color = vec4(c * (max(rq, br - T) / max(br, 1e-4)), 1.0);\n"
"}\n",
/* POST_DOWN */
"uniform sampler2D t_src;\n"
"uniform vec2 u_dir;\n"   /* the target's size */
"void main() {\n"
"    vec2 uv = gl_FragCoord.xy / u_dir;\n"
"    vec2 tx = 1.0 / vec2(textureSize(t_src, 0));\n"
"    vec3 a = texture(t_src, uv).rgb * 0.5;\n"
"    vec3 b = (texture(t_src, uv + vec2(-tx.x, -tx.y)).rgb + texture(t_src, uv + vec2(tx.x, -tx.y)).rgb\n"
"            + texture(t_src, uv + vec2(-tx.x, tx.y)).rgb + texture(t_src, uv + vec2(tx.x, tx.y)).rgb) * 0.125;\n"
"    o_color = vec4(a + b, 1.0);\n"
"}\n",
/* POST_UP: this level + a tent of the level below */
"uniform sampler2D t_lower, t_level;\n"
"uniform vec2 u_dir;\n"   /* the target's size */
"void main() {\n"
"    vec2 uv = gl_FragCoord.xy / u_dir;\n"
"    vec2 tx = 1.0 / vec2(textureSize(t_lower, 0));\n"
"    vec3 s = texture(t_lower, uv).rgb * 4.0;\n"
"    s += (texture(t_lower, uv + vec2(tx.x, 0)).rgb + texture(t_lower, uv - vec2(tx.x, 0)).rgb\n"
"        + texture(t_lower, uv + vec2(0, tx.y)).rgb + texture(t_lower, uv - vec2(0, tx.y)).rgb) * 2.0;\n"
"    s += texture(t_lower, uv + tx).rgb + texture(t_lower, uv - tx).rgb\n"
"       + texture(t_lower, uv + vec2(tx.x, -tx.y)).rgb + texture(t_lower, uv + vec2(-tx.x, tx.y)).rgb;\n"
"    o_color = vec4(texelFetch(t_level, ivec2(gl_FragCoord.xy), 0).rgb + s / 16.0, 1.0);\n"
"}\n",
/* POST_TONEMAP */
"uniform sampler2D t_src, t_bloom, t_motion;\n"
"float look_shoulder(float x, float k) { return x <= k ? x : k + (1.0 - k) * (1.0 - exp(-(x - k) / (1.0 - k))); }\n"
"void main() {\n"
"    ivec2 id = ivec2(gl_FragCoord.xy), lim = ivec2(u.size.xy) - 1;\n"
"    if (u.flags.y == 1) {\n"   /* RUSH_LOOK_DEBUG=motion */
"        vec4 m = texelFetch(t_motion, id, 0);\n"
"        o_color = vec4(abs(m.xy * u.size.xy) / 16.0, m.z / 3.0, 1.0);\n"
"        return;\n"
"    }\n"
"    vec3 c = texelFetch(t_src, id, 0).rgb;\n"
"    if (u.gradeP.w > 0.0) {\n"
"        vec3 nb = texelFetch(t_src, clamp(id + ivec2(1, 0), ivec2(0), lim), 0).rgb + texelFetch(t_src, clamp(id - ivec2(1, 0), ivec2(0), lim), 0).rgb\n"
"                + texelFetch(t_src, clamp(id + ivec2(0, 1), ivec2(0), lim), 0).rgb + texelFetch(t_src, clamp(id - ivec2(0, 1), ivec2(0), lim), 0).rgb;\n"
"        c = max(c + (c - nb * 0.25) * u.gradeP.w, 0.0);\n"
"    }\n"
"    vec2 uv = gl_FragCoord.xy * u.size.zw;\n"
"    if ((u.flags.x & F_BLOOM) != 0) c += texture(t_bloom, uv).rgb * u.bloomP.z;\n"
"    c *= u.gradeP.x;\n"
"    c = 0.18 * pow(max(c, 0.0) / 0.18, vec3(u.gradeP.y));\n"
"    // the shoulder: on the brightest channel (the hue kept), and for the HDR highlights more and more per channel, so an emissive\n"
"    // tube's core goes white inside its coloured glow\n"
"    float m = look_max3(c), k = 0.62;\n"
"    vec3 pc = vec3(look_shoulder(c.r, k), look_shoulder(c.g, k), look_shoulder(c.b, k));\n"
"    if (m > k) c *= look_shoulder(m, k) / m;\n"
"    c = mix(c, pc, smoothstep(1.0, 6.0, m) * u.scatterP.w);\n"
"    float l = look_luma(c);\n"
"    c = max(mix(vec3(l), c, u.gradeP.z), 0.0);\n"
"    float wsh = 1.0 - smoothstep(0.0, 0.3, l), whi = smoothstep(0.3, 0.9, l);\n"
"    c *= mix(vec3(1.0), u.gradeShadow.rgb, wsh) * mix(vec3(1.0), u.gradeHigh.rgb, whi);\n"
"    vec2 q = (uv - 0.5) * vec2(u.size.x * u.size.w, 1.0);\n"
"    c *= 1.0 - u.scatterP.y * smoothstep(0.35, 1.0, length(q) * 1.1);\n"
"    vec3 g = look_gamma(clamp(c, 0.0, 1.0));\n"
"    g += (look_hash(uvec2(id), uint(u.misc.x) * 3u + 7u) - 0.5) * u.scatterP.z;\n"   /* grain (and a dither against banding) */
"    o_color = vec4(clamp(g, 0.0, 1.0), 1.0);\n"
"}\n",
/* POST_IMAGE: the tone-mapped image into the framebuffer, and the scene's depth */
"uniform sampler2D t_src, t_depth;\n"
"void main() {\n"
"    o_color = vec4(texelFetch(t_src, ivec2(gl_FragCoord.xy), 0).rgb, 1.0);\n"
"    gl_FragDepth = texelFetch(t_depth, ivec2(gl_FragCoord.xy), 0).r;\n"
"}\n",
};

static GLuint post_program(int pass)
{
    size_t n = strlen(post_common) + strlen(post_main[pass]) + 1;
    char *fs = malloc(n);
    if (!fs) return 0;
    strcpy(fs, post_common); strcat(fs, post_main[pass]);
    char what[64];
    snprintf(what, sizeof what, "hle look %s", post_names[pass]);
    GLuint p = gl_program(what, post_vs, fs);
    free(fs);
    if (!p) return 0;
    glUseProgram(p);
    static const char *units[] = { "t_scene", "t_depth", "t_normal", "t_motion", "t_refl", "t_shadow", "t_src", "t_hist", "t_bloom",
                                   "t_lower", "t_level", "t_env", "t_scatter", "t_road" };
    for (int k = 0; k < (int)(sizeof units / sizeof units[0]); k++) {
        GLint loc = glGetUniformLocation(p, units[k]);
        if (loc >= 0) glUniform1i(loc, k);
    }
    GLuint bi = glGetUniformBlockIndex(p, "LookU");
    if (bi != GL_INVALID_INDEX) glUniformBlockBinding(p, bi, 1);
    glUseProgram(0);
    return p;
}
enum { UNIT_SCENE = 0, UNIT_DEPTH, UNIT_NORMAL, UNIT_MOTION, UNIT_REFL, UNIT_SHADOW, UNIT_SRC, UNIT_HIST, UNIT_BLOOM, UNIT_LOWER, UNIT_LEVEL,
       UNIT_ENV, UNIT_SCATTER, UNIT_ROAD };

static int has_ext(const char *name)
{
#ifdef __EMSCRIPTEN__
    const char *all = (const char *)glGetString(GL_EXTENSIONS);
    return all && strstr(all, name) != NULL;
#else
    (void)name;
    return 1;   /* GL 3.3 core: float render targets and their blending are core */
#endif
}

static GLint glb_loc(GLuint p, const char *n) { return glGetUniformLocation(p, n); }
static void glb_locations(GLuint p, HleGlbLocations *L)
{
    L->mvpf = glb_loc(p, "u_mvpf"); L->mv = glb_loc(p, "u_mv"); L->factor = glb_loc(p, "u_factor");
    L->lightCol = glb_loc(p, "u_lightCol"); L->lightDir = glb_loc(p, "u_lightDir"); L->flags = glb_loc(p, "u_flags");
    L->fog = glb_loc(p, "u_fog"); L->viewKick = glb_loc(p, "u_viewKick"); L->viewJitter = glb_loc(p, "u_viewJitter");
    L->viewMotion = glb_loc(p, "u_viewMotion"); L->light = glb_loc(p, "u_light");
}

HleLook *hle_look_new(HleRenderer *r)
{
#ifdef __EMSCRIPTEN__
    /* WebGL 2: render to float textures, and blend into them */
    if (!has_ext("EXT_color_buffer_float") || !has_ext("EXT_float_blend")) {
        fprintf(stderr, "[look] no EXT_color_buffer_float / EXT_float_blend: the look is off\n");
        return NULL;
    }
#endif
    HleLook *L = calloc(1, sizeof *L);
    if (!L) return NULL;
    int ok = 1;
    if (!r->lookProg) {
        r->lookProg = hle_shaders_look_program();
        r->lookGlbProg = hle_shaders_look_glb_program();
        r->shadowProg = hle_shaders_shadow_program();
        r->shadowGlbProg = hle_shaders_shadow_glb_program();
        ok = r->lookProg && r->lookGlbProg && r->shadowProg && r->shadowGlbProg;
        if (ok) {
            r->lookLoc[0] = glGetUniformLocation(r->lookProg, "u_viewKick");
            r->lookLoc[1] = glGetUniformLocation(r->lookProg, "u_viewJitter");
            r->lookLoc[2] = glGetUniformLocation(r->lookProg, "u_viewMotion");
            r->shadowLoc = glGetUniformLocation(r->shadowProg, "u_light");
            glb_locations(r->lookGlbProg, &r->lookGlbLoc);
            glb_locations(r->shadowGlbProg, &r->shadowGlbLoc);
        }
    }
    for (int k = 0; ok && k < POST_COUNT; k++) ok = (L->post[k] = post_program(k)) != 0;
    if (!ok) { fprintf(stderr, "[look] shader build failed: the look is off\n"); hle_look_free(L); return NULL; }
    L->dirLoc = glGetUniformLocation(L->post[POST_BLUR], "u_dir");
    glGenBuffers(1, &L->ubo);
    glGenBuffers(1, &L->prevVbo);
    glGenVertexArrays(1, &L->emptyVao);
    const char *e = getenv("RUSH_LOOK_TRACE");
    L->trace = e && strcmp(e, "1") == 0;
    e = getenv("RUSH_LOOK_TIMES");
    L->timing = e && strcmp(e, "1") == 0;
#ifdef __EMSCRIPTEN__
    if (L->timing && has_ext("EXT_disjoint_timer_query_webgl2")) L->hasTimer = 1;
#else
    if (L->timing) L->hasTimer = 1;
#endif
    if (L->hasTimer) { glGenQueries(MAX_STAGES, L->queries[0]); glGenQueries(MAX_STAGES, L->queries[1]); }
    e = getenv("RUSH_DRESS");
    if (!(e && strcmp(e, "0") == 0)) L->dress = hle_dress_new(r->forest.resources);
    e = getenv("RUSH_REBUILD");
    if (!(e && strcmp(e, "0") == 0)) L->rebuild = hle_rebuild_new(r->forest.resources);
    return L;
}

static void target_free(Target *t)
{
    if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
    if (t->tex) glDeleteTextures(1, &t->tex);
    memset(t, 0, sizeof *t);
}

void hle_look_free(HleLook *L)
{
    if (!L) return;
    for (int k = 0; k < POST_COUNT; k++) if (L->post[k]) glDeleteProgram(L->post[k]);
    Target *all[] = { &L->color, &L->normal, &L->motion, &L->depthTex, &L->shadow, &L->refl, &L->reflB, &L->hdrA, &L->hdrB, &L->hist[0],
                      &L->hist[1], &L->output };
    for (size_t k = 0; k < sizeof all / sizeof all[0]; k++) target_free(all[k]);
    for (int k = 0; k < BLOOM_LEVELS; k++) { target_free(&L->bloom[k]); target_free(&L->bloomUp[k]); }
    if (L->ubo) glDeleteBuffers(1, &L->ubo);
    if (L->prevVbo) glDeleteBuffers(1, &L->prevVbo);
    if (L->emptyVao) glDeleteVertexArrays(1, &L->emptyVao);
    if (L->hasTimer) { glDeleteQueries(MAX_STAGES, L->queries[0]); glDeleteQueries(MAX_STAGES, L->queries[1]); }
    free(L->scene); free(L->hidden); free(L->carCall); free(L->callMotion);
    hle_dress_free(L->dress);
    hle_rebuild_free(L->rebuild);
    free(L);
}

/* a texture (and its own framebuffer when `fbo`) of the given format, remade when the size changes */
static void target(Target *t, GLenum internal, GLenum format, GLenum type, int w, int h, int linear, int fbo)
{
    if (t->tex && t->w == w && t->h == h) return;
    target_free(t);
    glGenTextures(1, &t->tex);
    glBindTexture(GL_TEXTURE_2D, t->tex);
    glTexImage2D(GL_TEXTURE_2D, 0, (GLint)internal, w, h, 0, format, type, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    t->w = w; t->h = h;
    if (fbo) {
        glGenFramebuffers(1, &t->fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
    }
}
static void float_target(Target *t, int w, int h, int linear) { target(t, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, w, h, linear, 1); }

/* the scene's four targets on one framebuffer (color.fbo), and the shadow map's depth texture with comparison */
static int make_targets(HleLook *L, int W, int H)
{
    if (L->W != W || L->H != H) {
        target_free(&L->color); target_free(&L->normal); target_free(&L->motion); target_free(&L->depthTex);
        L->historyValid = 0;
    }
    if (!L->color.fbo) {
        target(&L->color, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, W, H, 1, 0);
        target(&L->normal, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, W, H, 0, 0);
        target(&L->motion, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, W, H, 0, 0);
        target(&L->depthTex, GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, W, H, 0, 0);
        glGenFramebuffers(1, &L->color.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, L->color.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, L->color.tex, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, L->normal.tex, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, L->motion.tex, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, L->depthTex.tex, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            fprintf(stderr, "[look] scene framebuffer incomplete\n");
            return 0;
        }
    }
    if (!L->shadow.fbo) {
        target(&L->shadow, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, SHADOW_SIZE, SHADOW_SIZE, 1, 0);
        glBindTexture(GL_TEXTURE_2D, L->shadow.tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
        glBindTexture(GL_TEXTURE_2D, 0);
        glGenFramebuffers(1, &L->shadow.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, L->shadow.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, L->shadow.tex, 0);
        GLenum none = GL_NONE;
        glDrawBuffers(1, &none);
    }
    int W2 = (W + 1) / 2, H2 = (H + 1) / 2;
    float_target(&L->refl, W2, H2, 1); float_target(&L->reflB, W2, H2, 1);
    float_target(&L->hdrA, W, H, 1); float_target(&L->hdrB, W, H, 1);
    if (L->hist[0].w != W || L->hist[0].h != H) L->historyValid = 0;
    float_target(&L->hist[0], W, H, 1); float_target(&L->hist[1], W, H, 1);
    int w = W2, h = H2;
    for (int k = 0; k < BLOOM_LEVELS; k++) {
        float_target(&L->bloom[k], w, h, 1); float_target(&L->bloomUp[k], w, h, 1);
        w = w / 2 > 0 ? w / 2 : 1; h = h / 2 > 0 ? h / 2 : 1;
    }
    target(&L->output, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, W, H, 0, 1);
    L->W = W; L->H = H;
    return 1;
}

/* ---- frame analysis (RHLELook.analyse) ---- */
static const char *call_name(const HleFrame *f, int c)
{
    if (c < 0 || c >= f->ncalls) return NULL;
    int o = f->calls[c].objectIndex;
    return o >= 0 && o < f->nobjs ? f->objects[o].name : NULL;
}
static int is_car(const char *n)
{
    return n && (strncmp(n, "CAR", 3) == 0 || strncmp(n, "WHEEL", 5) == 0 || strncmp(n, "TIRE", 4) == 0 || strncmp(n, "WINGS", 5) == 0);
}
static int blend_of(const HleRenderer *r, const HleDraw *d)
{
    HleDrawState s;
    hle_draw_state(r, d, 1, &s);
    return s.blend;
}

static int analyse(HleLook *L, const HleRenderer *r, const HleFrame *f)
{
    if (L->analysed == f->serial && L->scene) return 1;
    if (f->ndraws > L->sceneCap) {
        free(L->scene); free(L->hidden);
        L->scene = calloc((size_t)f->ndraws, 1); L->hidden = calloc((size_t)f->ndraws, 1);
        L->sceneCap = L->scene && L->hidden ? f->ndraws : 0;
        if (!L->sceneCap) return 0;
    }
    if (f->ncalls > L->callCap) {
        free(L->carCall); free(L->callMotion);
        L->carCall = calloc((size_t)f->ncalls, 1); L->callMotion = calloc((size_t)f->ncalls, sizeof *L->callMotion);
        L->callCap = L->carCall && L->callMotion ? f->ncalls : 0;
        if (!L->callCap) return 0;
    }
    memset(L->scene, 0, (size_t)f->ndraws); memset(L->hidden, 0, (size_t)f->ndraws);
    if (f->ncalls) memset(L->carCall, 0, (size_t)f->ncalls);
    int first3D = f->ndraws;
    int32_t scissors[4][4];
    L->views = 0;
    for (int i = 0; i < f->ndraws; i++) {   /* the 3D draws that are not HUD icons, and anything drawn before the first of them */
        const HleDraw *d = &f->draws[i];
        if (d->kind != 0 || d->n == 0 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
        float wMax = -1e30f;
        for (uint32_t v = d->first; v < d->first + d->n; v++) { float w = vf(f->verts, (int)v, 3); if (w > wMax) wMax = w; }
        if (wMax >= HLE_ICON_MAX_W) {
            L->scene[i] = 1; if (i < first3D) first3D = i;
            int known = 0;
            for (int k = 0; k < L->views && k < 4; k++) known |= memcmp(scissors[k], d->scissor, sizeof scissors[k]) == 0;
            if (!known) { if (L->views < 4) memcpy(scissors[L->views], d->scissor, sizeof scissors[0]); L->views++; }
        }
    }
    for (int i = 0; i < first3D; i++) L->scene[i] = 1;
    float bodies[64][3];
    int nb = 0;
    for (int c = 0; c < f->ncalls; c++) {
        const char *n = call_name(f, c);
        if (!is_car(n)) continue;
        L->carCall[c] = 1;
        if (strstr(n, "FRAME") && nb < 64) { bodies[nb][0] = f->calls[c].mv[12]; bodies[nb][1] = f->calls[c].mv[13]; bodies[nb][2] = f->calls[c].mv[14]; nb++; }
    }
    /* the game's blob shadows: one blended quad of no call that does not write depth, centred under a car body (one view only: with split
     * screen there are no shadows of ours) */
    for (int i = 0; i < f->ndraws && L->views <= 1; i++) {
        const HleDraw *d = &f->draws[i];
        if (!L->scene[i] || d->kind != 0 || d->call >= 0 || d->n != 6 || ((d->omL >> 5) & 1) != 0) continue;
        if ((uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
        int b = blend_of(r, d);
        if (b != 1 && b != 3) continue;   /* alpha, multiply */
        float c[3] = { 0, 0, 0 };
        for (uint32_t v = d->first; v < d->first + d->n; v++) for (int k = 0; k < 3; k++) c[k] += vf(f->verts, (int)v, 6 + k) / (float)d->n;
        for (int k = 0; k < nb; k++) {
            float dx = c[0] - bodies[k][0], dy = c[1] - bodies[k][1], dz = c[2] - bodies[k][2];
            if (dx * dx + dy * dy + dz * dz < 120.0f * 120.0f) { L->hidden[i] = 1; break; }
        }
    }
    L->analysed = f->serial;
    return 1;
}

/* world -> N64 clip, least squares over the 3D view's vertices (RHLELook.fitViewProjection); column-major out */
static int fit_view_projection(const HleLook *L, const HleFrame *f, const uint8_t *verts, float out[16])
{
    double ata[16] = { 0 }, atb[4][4] = { { 0 } };
    int n = 0;
    for (int i = 0; i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (!L->scene[i] || d->kind != 0 || d->n == 0 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
        uint32_t step = d->n / 12 > 0 ? d->n / 12 : 1;
        for (uint32_t v = d->first; v < d->first + d->n; v += step) {
            double x[4] = { vf(verts, (int)v, 6), vf(verts, (int)v, 7), vf(verts, (int)v, 8), 1 };
            double c[4] = { vf(verts, (int)v, 0), vf(verts, (int)v, 1), vf(verts, (int)v, 2), vf(verts, (int)v, 3) };
            if (c[3] <= 1) continue;
            for (int a = 0; a < 4; a++) { for (int b = 0; b < 4; b++) ata[a * 4 + b] += x[a] * x[b]; for (int rr = 0; rr < 4; rr++) atb[rr][a] += x[a] * c[rr]; }
            n++;
        }
    }
    if (n <= 16) return 0;
    float rows[4][4];
    for (int rr = 0; rr < 4; rr++) {
        double A[16], b[4];
        memcpy(A, ata, sizeof A); memcpy(b, atb[rr], sizeof b);
        for (int c = 0; c < 4; c++) {
            int piv = c;
            for (int k = c; k < 4; k++) if (fabs(A[k * 4 + c]) > fabs(A[piv * 4 + c])) piv = k;
            if (fabs(A[piv * 4 + c]) < 1e-12) return 0;
            if (piv != c) { for (int k = 0; k < 4; k++) { double t = A[c * 4 + k]; A[c * 4 + k] = A[piv * 4 + k]; A[piv * 4 + k] = t; } double t = b[c]; b[c] = b[piv]; b[piv] = t; }
            for (int k = 0; k < 4; k++) if (k != c) {
                double q = A[k * 4 + c] / A[c * 4 + c];
                for (int j = 0; j < 4; j++) A[k * 4 + j] -= q * A[c * 4 + j];
                b[k] -= q * b[c];
            }
        }
        for (int k = 0; k < 4; k++) rows[rr][k] = (float)(b[k] / A[k * 4 + k]);
    }
    m4_rows(out, rows);
    return 1;
}

/* orthographic world -> clip from the sun around `centre`, snapped to whole shadow-map texels (RHLELook.sunViewProjection) */
static void sun_view_projection(const float sunIn[3], const float centre[3], float e, float out[16])
{
    float f[3] = { -sunIn[0], -sunIn[1], -sunIn[2] }, up[3] = { 0, 1, 0 }, x[3] = { 1, 0, 0 }, r[3], u[3];
    v3_normalize(f);
    v3_cross(f, up, r);
    if (v3_dot(r, r) < 1e-8f) v3_cross(f, x, r);
    v3_normalize(r);
    v3_cross(r, f, u);
    const float depth = 20000, texel = 2 * e / SHADOW_SIZE;
    float cr = roundf(v3_dot(r, centre) / texel) * texel, cu = roundf(v3_dot(u, centre) / texel) * texel;
    float rows[4][4] = { { r[0] / e, r[1] / e, r[2] / e, -cr / e },
                         { u[0] / e, u[1] / e, u[2] / e, -cu / e },
                         { f[0] / (2 * depth), f[1] / (2 * depth), f[2] / (2 * depth), -v3_dot(f, centre) / (2 * depth) + 0.5f },
                         { 0, 0, 0, 1 } };
    m4_rows(out, rows);
}

static float halton(int i, int b) { float f = 1, r = 0; while (i > 0) { f /= (float)b; r += f * (float)(i % b); i /= b; } return r; }
static float lin(float c) { return powf(c, 2.2f); }

/* each call's mean screen motion over 1/60 s (RHLELook.callMotion) */
static void call_motion(HleLook *L, const HleFrame *f, const uint8_t *cur, const uint8_t *prev, float xScale)
{
    for (int c = 0; c < f->ncalls; c++) {
        const HleCall *call = &f->calls[c];
        float sx = 0, sy = 0; int n = 0;
        for (int di = call->firstDraw; di < call->firstDraw + call->drawCount && di < f->ndraws; di++) {
            const HleDraw *d = &f->draws[di];
            if (d->kind != 0 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
            uint32_t step = d->n / 8 > 0 ? d->n / 8 : 1;
            for (uint32_t v = d->first; v < d->first + d->n; v += step) {
                float aw = vf(cur, (int)v, 3), bw = vf(prev, (int)v, 3);
                if (aw <= 1e-3f || bw <= 1e-3f) continue;
                sx += vf(cur, (int)v, 0) / aw - vf(prev, (int)v, 0) / bw;
                sy += vf(cur, (int)v, 1) / aw - vf(prev, (int)v, 1) / bw;
                n++;
            }
        }
        L->callMotion[c][0] = n ? sx / (float)n * xScale : 0;
        L->callMotion[c][1] = n ? sy / (float)n : 0;
    }
}

/* the FOV kick (boost) and the camera shake (speed), as clip x / y scale and offset (RHLELook.viewKick) */
static void view_kick(HleLook *L, const HleLookInputs *in, float kick[4])
{
    float dt = (float)(in->refreshInterval < 1.0 / 240 ? 1.0 / 240 : in->refreshInterval > 0.1 ? 0.1 : in->refreshInterval);
    float accel = (in->speed - L->lastSpeed) / dt;
    L->lastSpeed = in->speed;
    if (in->boosting || accel > 80) L->boostHold = 0.6;
    L->boostHold = L->boostHold - dt > 0 ? L->boostHold - dt : 0;
    float target = L->boostHold > 0 ? 1.0f : 0.0f;
    float rate = dt * (target > L->boostLevel ? 8.0f : 2.5f);
    L->boostLevel += (target - L->boostLevel) * (rate < 1 ? rate : 1);
    float k = 1 - FOV_KICK * L->boostLevel;
    float t = (float)L->frameNumber * dt * 60;
    float a = 0.0014f * (in->speed / 250 < 1 ? in->speed / 250 : 1) * (0.6f + 0.8f * L->boostLevel);
    kick[0] = k; kick[1] = k;
    kick[2] = a * (sinf(t * 1.7f) * 0.6f + sinf(t * 3.1f + 1.3f) * 0.4f);
    kick[3] = a * (sinf(t * 2.3f + 0.4f) * 0.6f + sinf(t * 4.3f + 2.1f) * 0.4f);
}

/* the motion blur's shutter scale by speed this refresh (see BLUR_SPEED_MID), eased from the last refresh's (RHLELook.blurSpeedScale) */
static float blur_speed_scale(HleLook *L, const HleLookInputs *in)
{
    float dt = (float)(in->refreshInterval < 1.0 / 240 ? 1.0 / 240 : in->refreshInterval > 0.1 ? 0.1 : in->refreshInterval);
    float s = in->speed < 0 ? 0 : in->speed;
    float target = s < BLUR_SPEED_MID ? BLUR_SCALE_STILL + (1 - BLUR_SCALE_STILL) * s / BLUR_SPEED_MID
                 : s < BLUR_SPEED_TOP ? 1 + (BLUR_SCALE_TOP - 1) * (s - BLUR_SPEED_MID) / (BLUR_SPEED_TOP - BLUR_SPEED_MID)
                 : BLUR_SCALE_TOP;
    float rate = dt * BLUR_SCALE_RATE;
    L->blurScale = L->blurScale <= 0 ? target : L->blurScale + (target - L->blurScale) * (rate < 1 ? rate : 1);
    return L->blurScale;
}

/* RUSH_LOOK_DUMP=N (dev, for placing scenery dressing, hle_dress.c): every N frames the camera (eye, heading) and the 3D view's
 * depth-writing world triangles in the draw list's world space (HleFrameSpace: tools/dress/ turns them into the game's world), with
 * each draw's texture key, to stderr. RUSH_LOOK_DUMP_ALL=1: every 3D world draw, depth-writing or not, as "[tri2] key zupd decal forest-kind"
 * (tools/rebuild/: the markings and decals, and which draws are trees, for the rebuilt stretch's layout). */
static void dump_frame(const HleLook *L, const HleRenderer *r, const HleFrame *f, const uint8_t *cur, const HleEnvScene *sc)
{
    static int every = -1, all = 0;
    if (every < 0) { const char *e = getenv("RUSH_LOOK_DUMP"); every = e ? atoi(e) : 0; e = getenv("RUSH_LOOK_DUMP_ALL"); all = e && *e == '1'; }
    if (every <= 0 || !sc || L->frameNumber % every != 0) return;
    const float *fw = sc->camera.forward;
    HleFrameSpace space;
    if (!hle_frame_space(f, 0, r->forest.nshownEyes ? (const float (*)[3])r->forest.shownEyes : NULL, r->forest.nshownEyes, &space)) return;
    fprintf(stderr, "[dump] frame %d eye %.2f %.2f %.2f xsign %.0f fwd %.3f %.3f %.3f\n", L->frameNumber, space.eye[0], space.eye[1], space.eye[2],
            space.xSign, fw[0], fw[1], fw[2]);
    for (int i = 0; i < f->ndraws; i++) {
        const HleDraw *d = &f->draws[i];
        if (!L->scene[i] || d->kind != 0 || d->n < 3 || (uint64_t)d->first + d->n > (uint64_t)f->nverts) continue;
        if (d->call >= 0 && d->call < f->ncalls && L->carCall[d->call]) continue;
        HleDrawState s;
        hle_draw_state(r, d, 1, &s);
        if (!s.zupd && !all) continue;
        unsigned long long key = d->ntiles > 0 && d->tex[0] >= 0 && d->tex[0] < f->ntex ? (unsigned long long)f->tex[d->tex[0]].key : 0;
        int kind = hle_forest_kind(f, d, NULL);
        for (uint32_t v = d->first; v + 2 < d->first + d->n; v += 3) {
            if (all) fprintf(stderr, "[tri2] %llx %d %d %d", key, s.zupd, s.decal, kind);
            else fprintf(stderr, "[tri] %llx", key);
            for (int k = 0; k < 3; k++)
                fprintf(stderr, " %.0f %.0f %.0f", vf(cur, (int)(v + k), 6), vf(cur, (int)(v + k), 7), vf(cur, (int)(v + k), 8));
            if (all) for (int k = 0; k < 3; k++) fprintf(stderr, " %.3f %.3f", vf(cur, (int)(v + k), 4), vf(cur, (int)(v + k), 5));
            fprintf(stderr, "\n");
        }
    }
}

/* ---- passes ---- */
static double now_ms(void)
{
#ifdef __EMSCRIPTEN__
    return emscripten_get_now();
#else
    return (double)SDL_GetPerformanceCounter() * 1000.0 / (double)SDL_GetPerformanceFrequency();
#endif
}
/* RUSH_LOOK_TIMES=1 (dev): each stage's GPU time from GL_TIME_ELAPSED queries (WebGL: EXT_disjoint_timer_query_webgl2), read a frame later;
 * without the queries, the wall time between 1-pixel read-backs (a rough bound only) */
static double g_stageStart;
static double g_wallMs[MAX_STAGES];
static void stage_begin(HleLook *L)
{
    int b = L->queryFrame & 1, k = L->queryCount[b];
    if (!L->timing || k >= MAX_STAGES) return;
    if (L->hasTimer) glBeginQuery(GL_TIME_ELAPSED, L->queries[b][k]);
    else { unsigned char px[4]; glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px); g_stageStart = now_ms(); }
}
static void stage_end(HleLook *L, const char *name)
{
    int b = L->queryFrame & 1, k = L->queryCount[b];
    if (!L->timing || k >= MAX_STAGES) return;
    if (L->hasTimer) glEndQuery(GL_TIME_ELAPSED);
    else { unsigned char px[4]; glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px); g_wallMs[k] = now_ms() - g_stageStart; }
    L->queryNames[b][k] = name;
    L->queryCount[b] = k + 1;
}
/* every 30 frames: the previous frame's stages (their queries are done by now) */
static void stages_report(HleLook *L)
{
    if (!L->timing) return;
    int b = L->queryFrame & 1, pb = b ^ 1;
    if (L->queryFrame % 30 == 1 && L->queryCount[pb]) {
        fprintf(stderr, "[look] stage ms%s:", L->hasTimer ? "" : " (wall, read-back)");
        for (int k = 0; k < L->queryCount[pb]; k++) {
            double ms = g_wallMs[k];
            if (L->hasTimer) {
#ifdef __EMSCRIPTEN__
                GLuint ns = 0;
                glGetQueryObjectuiv(L->queries[pb][k], GL_QUERY_RESULT, &ns);
#else
                uint64_t ns = 0;
                glGetQueryObjectui64v(L->queries[pb][k], GL_QUERY_RESULT, &ns);
#endif
                ms = (double)ns / 1e6;
            }
            fprintf(stderr, " %s %.3f", L->queryNames[pb][k], ms);
        }
        fprintf(stderr, "\n");
    }
    L->queryFrame++;
    L->queryCount[L->queryFrame & 1] = 0;
}

static void bind_tex(int unit, GLenum kind, GLuint t) { glActiveTexture(GL_TEXTURE0 + (GLenum)unit); glBindTexture(kind, t); }
static void draw_into(const Target *t, int w, int h)
{
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glViewport(0, 0, w, h);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

int hle_look_draw(HleLook *L, HleRenderer *r, HleFrame *f, const uint8_t *verts, const uint8_t *prev, int W, int H, const HleLookInputs *in)
{
    if (!L || !f || W <= 0 || H <= 0) return 0;
    const uint8_t *cur = verts ? verts : f->verts;
    if (!analyse(L, r, f)) return 0;
    float n64VP[16];
    if (!fit_view_projection(L, f, cur, n64VP)) return 0;
    GLint outFbo = 0, vp0[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &outFbo);
    glGetIntegerv(GL_VIEWPORT, vp0);
    if (!make_targets(L, W, H)) { glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)outFbo); return 0; }
    L->frameNumber++;
    Venue v = venue_preset(in->venue);
    float kick[4];
    view_kick(L, in, kick);
    float blurScale = blur_speed_scale(L, in);
    float jitter[4] = { 0, 0, 0, 0 };
    int i8 = L->frameNumber % 8 + 1;
    jitter[0] = (halton(i8, 2) - 0.5f) * 2 / (float)W;
    jitter[1] = (halton(i8, 3) - 0.5f) * 2 / (float)H;   /* GL: y up (Metal: down); either way a sub-pixel offset */
    if (L->trace && L->frameNumber % 30 == 0)
        fprintf(stderr, "[look] venue %d speed %.1f boost pad %d level %.2f shown fields %.1f kick %.3f blur %.2f\n", in->venue, in->speed,
                in->boosting, L->boostLevel, in->shownFields, kick[0], blurScale);

    float xScale = (r->pass.hasFirstScene ? r->pass.firstSceneScale : (4.0f / 3.0f) / r->config.aspect) * kick[0];
    float sun[3] = { v.sun[0], v.sun[1], v.sun[2] };
    v3_normalize(sun);
    const HleEnvScene *envScene = hle_env_scene(r, f, cur);
    float centre[3] = { 0, 0, 0 };
    if (envScene) memcpy(centre, envScene->centre, sizeof centre);
    /* the scenery's shadows need the map ahead of the car and wider: centred SHADOW_AHEAD of the extent along the camera's heading */
    int oneView = L->views <= 1;
    int sceneryShadows = v.sceneryShadows && oneView && envScene && !(getenv("RUSH_LOOK_OFF") && strstr(getenv("RUSH_LOOK_OFF"), "scenery"));
    float extent = sceneryShadows ? SCENERY_SHADOW_HALF_EXTENT : SHADOW_HALF_EXTENT;
    if (sceneryShadows) {
        float fw[3] = { envScene->camera.forward[0], 0, envScene->camera.forward[2] };
        v3_normalize(fw);
        for (int k = 0; k < 3; k++) centre[k] += fw[k] * extent * SHADOW_AHEAD;
    }
    float lightVP[16];
    sun_view_projection(sun, centre, extent, lightVP);
    dump_frame(L, r, f, cur, envScene);
    /* the rebuilt stretch (one view): the N64 scenery inside it hidden from the scene pass, the rebuild drawn after the sky (below) */
    HleFrameSpace rbSpace;
    int rebuild = L->rebuild && oneView && hle_rebuild_active(L->rebuild, in->venue, r->maxAnisotropy) &&
                  hle_frame_space(f, 0, r->forest.nshownEyes ? (const float (*)[3])r->forest.shownEyes : NULL, r->forest.nshownEyes, &rbSpace);
    const uint8_t *sceneVerts = verts;
    if (rebuild) {   /* the rebuilt stretch's air: denser lit haze tinted violet, a stronger bloom halo on its lamps and signs */
        v.fogDensity *= 1.6f; v.scatter *= 1.5f; v.bloomIntensity *= 1.25f;
        const float violet[3] = { 0.17f, 0.13f, 0.27f };
        for (int k = 0; k < 3; k++) v.fogColor[k] = v.fogColor[k] * 0.5f + violet[k] * 0.5f;
        const uint8_t *hv = hle_rebuild_hide(L->rebuild, f, cur, L->scene, L->carCall, L->hidden, &rbSpace);
        if (hv) sceneVerts = hv;
    }
    /* render2 (RUSH_RENDER=wgpu, a venue with a rebuilt stretch): it draws the world (the stretch and the game's own track around it), the
     * cars on its own canvas; this one keeps only the HUD, over a transparent clear (hle_render2.c) */
    /* without the rebuild (RUSH_REBUILD=0): render2 remasters the game's own track in place, its frame space taken here */
    HleFrameSpace r2Space;
    int r2 = 0;
    if (hle_render2_enabled() && oneView) {
        if (rebuild) r2 = hle_render2_frame(L->rebuild, r, f, cur, sceneVerts, L->scene, L->hidden, L->carCall, &rbSpace, n64VP, in->venue);
        else if (!L->rebuild && hle_frame_space(f, 0, r->forest.nshownEyes ? (const float (*)[3])r->forest.shownEyes : NULL, r->forest.nshownEyes, &r2Space))
            r2 = hle_render2_frame(NULL, r, f, cur, cur, L->scene, L->hidden, L->carCall, &r2Space, n64VP, in->venue);
    }
    if (r2) {
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)outFbo);
        glViewport(vp0[0], vp0[1], vp0[2], vp0[3]);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0, 0, 0, 0);
        glDepthMask(GL_TRUE);
        glClearDepthf(1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        r->pass.filter = L->scene; r->pass.filterKeep = 0;
        hle_renderer_encode(r, f, W, H, verts);
        memset(&r->pass, 0, sizeof r->pass);
        L->historyValid = 0;
        return 1;
    }
    if (hle_render2_enabled()) hle_render2_game_frame();   /* this frame is the look's own: render2's canvas (last frame's) hides */
    if (prev) {
        call_motion(L, f, cur, prev, xScale);
    }
    HleEncodePass pass;
    memset(&pass, 0, sizeof pass);
    pass.filter = L->scene; pass.filterKeep = 1;
    pass.hidden = L->hidden;
    pass.carCall = L->carCall;
    pass.callMotion = prev ? (const float (*)[2])L->callMotion : NULL;
    pass.lightGain = v.lightGain;
    pass.prevVbo = prev ? L->prevVbo : 0;
    pass.prevVerts = prev;
    memcpy(r->forest.sunDirection, v.sun, sizeof v.sun); memcpy(r->forest.sunColor, v.sunColor, sizeof v.sunColor);
    int savedSamples = r->samples;
    r->samples = 1;

    /* the shadow map */
    int shadows = envScene != NULL && oneView;
    if (shadows) {
        stage_begin(L);
        glBindFramebuffer(GL_FRAMEBUFFER, L->shadow.fbo);
        glViewport(0, 0, SHADOW_SIZE, SHADOW_SIZE);
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_TRUE);
        glClearDepth(1.0);
        glClear(GL_DEPTH_BUFFER_BIT);
        HleEncodePass sp = pass;
        sp.pass = HLE_PASS_LOOK_SHADOW;
        sp.filter = L->scene;
        memcpy(sp.light, lightVP, sizeof lightVP);
        unsigned char *casters = malloc((size_t)f->ndraws);
        if (casters) {
            /* the cars, and the volumetric trees (hle_forest.c) when they are drawn */
            int trees = r->config.highQuality && r->config.trees3D;
            for (int i = 0; i < f->ndraws; i++) {
                int c = f->draws[i].call;
                casters[i] = L->scene[i] && (sceneryShadows || (c >= 0 && c < f->ncalls && L->carCall[c]) ||
                                             (trees && hle_forest_kind(f, &f->draws[i], NULL) != HLE_FOREST_NONE));
            }
            sp.filter = casters;
            r->pass = sp;
            hle_renderer_encode(r, f, SHADOW_SIZE, SHADOW_SIZE, verts);
            free(casters);
        }
        stage_end(L, "shadow");
    }

    /* the scene */
    stage_begin(L);
    glBindFramebuffer(GL_FRAMEBUFFER, L->color.fbo);
    GLenum bufs[3] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2 };
    glDrawBuffers(3, bufs);
    glViewport(0, 0, W, H);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    const float black[4] = { 0, 0, 0, 1 }, zero[4] = { 0, 0, 0, 0 }, one = 1;
    glClearBufferfv(GL_COLOR, 0, black);
    glClearBufferfv(GL_COLOR, 1, zero);
    glClearBufferfv(GL_COLOR, 2, zero);
    glClearBufferfv(GL_DEPTH, 0, &one);
    pass.pass = HLE_PASS_LOOK_SCENE;
    memcpy(pass.kick, kick, sizeof kick);
    memcpy(pass.jitter, jitter, sizeof jitter);
    r->pass = pass;
    if (rebuild && L->sceneCap >= f->ndraws) {
        /* the scene in two encodes around the rebuilt stretch: the draws before the first depth-writing world draw (the sky, the
         * backdrop: they write no depth and would paint over it), the rebuild, then the rest of the scene depth tested against it
         * (the game's own decals, smoke and glows land on it) */
        int split = f->ndraws;
        for (int i = 0; i < f->ndraws && split == f->ndraws; i++) {
            const HleDraw *d = &f->draws[i];
            if (!L->scene[i] || d->kind != 0 || (d->call >= 0 && d->call < f->ncalls && L->carCall[d->call])) continue;
            HleDrawState st;
            hle_draw_state(r, d, 1, &st);
            if (st.zupd) split = i;
        }
        unsigned char *phase = malloc((size_t)f->ndraws);
        if (phase) {
            for (int i = 0; i < f->ndraws; i++) phase[i] = L->scene[i] && i < split;
            r->pass.filter = phase;
            hle_renderer_encode(r, f, W, H, sceneVerts);
            float ps = r->pass.hasFirstScene ? r->pass.firstSceneScale : L->placeScale > 0 ? L->placeScale : (4.0f / 3.0f) / r->config.aspect;
            float po = r->pass.hasFirstScene ? r->pass.firstSceneOffset : L->placeOffset;
            float P0[16], K0[16], KP0[16], vp0[16];
            float pr0[4][4] = { { ps, 0, 0, po }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
            float kr0[4][4] = { { kick[0], 0, 0, kick[2] }, { 0, kick[1], 0, kick[3] }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
            m4_rows(P0, pr0); m4_rows(K0, kr0);
            m4_mul(K0, P0, KP0); m4_mul(KP0, n64VP, vp0);
            glBindFramebuffer(GL_FRAMEBUFFER, L->color.fbo);
            glDrawBuffers(3, bufs);
            glViewport(0, 0, W, H);
            hle_rebuild_draw(L->rebuild, &rbSpace, vp0, jitter);
            for (int i = 0; i < f->ndraws; i++) phase[i] = L->scene[i] && i >= split;
            HleEncodePass keep = r->pass;
            r->pass = pass;
            r->pass.filter = phase;
            r->pass.hasFirstScene = keep.hasFirstScene; r->pass.firstSceneScale = keep.firstSceneScale; r->pass.firstSceneOffset = keep.firstSceneOffset;
            hle_renderer_encode(r, f, W, H, sceneVerts);
            r->pass.filter = L->scene;
            free(phase);
        } else hle_renderer_encode(r, f, W, H, sceneVerts);
    } else hle_renderer_encode(r, f, W, H, sceneVerts);
    float placeScale = r->pass.hasFirstScene ? r->pass.firstSceneScale : (4.0f / 3.0f) / r->config.aspect;
    float placeOffset = r->pass.hasFirstScene ? r->pass.firstSceneOffset : 0;
    memset(&r->pass, 0, sizeof r->pass);
    r->pass.hasFirstScene = 1; r->pass.firstSceneScale = placeScale; r->pass.firstSceneOffset = placeOffset;
    L->placeScale = placeScale; L->placeOffset = placeOffset;
    r->samples = savedSamples;
    float P[16], K[16], KP[16], vp[16];
    float pr[4][4] = { { placeScale, 0, 0, placeOffset }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
    float kr[4][4] = { { kick[0], 0, 0, kick[2] }, { 0, kick[1], 0, kick[3] }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
    m4_rows(P, pr); m4_rows(K, kr);
    m4_mul(K, P, KP); m4_mul(KP, n64VP, vp);
    stage_end(L, "scene");

    /* the scenery dressing (one view only): into the scene targets, depth tested against the game's scene */
    HleDressRoad road;
    memset(&road, 0, sizeof road);
    if (L->dress && oneView && !rebuild) {   /* (a rebuilt stretch replaces the dressing) */
        stage_begin(L);
        glBindFramebuffer(GL_FRAMEBUFFER, L->color.fbo);
        glDrawBuffers(3, bufs);
        glViewport(0, 0, W, H);
        HleFrameSpace space;
        int known = hle_frame_space(f, 0, r->forest.nshownEyes ? (const float (*)[3])r->forest.shownEyes : NULL, r->forest.nshownEyes, &space);
        hle_dress_draw(L->dress, known ? &space : NULL, in->venue, vp, jitter, &road);
        stage_end(L, "dressing");
    }

    /* the uniforms */
    LookU u;
    memset(&u, 0, sizeof u);
    memcpy(u.vp, vp, sizeof vp);
    if (!m4_inverse(vp, u.invVp)) { glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)outFbo); return 0; }
    memcpy(u.lightVp, lightVP, sizeof lightVP);
    u.size[0] = (float)W; u.size[1] = (float)H; u.size[2] = 1.0f / (float)W; u.size[3] = 1.0f / (float)H;
    u.sunDir[0] = sun[0]; u.sunDir[1] = sun[1]; u.sunDir[2] = sun[2];
    float s4[4] = { sun[0], sun[1], sun[2], 0 }, sc[4];
    m4_vec(vp, s4, sc);
    if (sc[3] > 0) {
        float ux = sc[0] / sc[3] * 0.5f + 0.5f, uy = sc[1] / sc[3] * 0.5f + 0.5f;
        float off = fmaxf(0, fmaxf(fabsf(ux - 0.5f), fabsf(uy - 0.5f)) - 0.5f);
        u.sunScreen[0] = ux; u.sunScreen[1] = uy; u.sunScreen[2] = 1; u.sunScreen[3] = fmaxf(0, 1 - off * 2.5f);
    }
    for (int k = 0; k < 3; k++) { u.sunColor[k] = lin(v.sunColor[k]); u.fogColor[k] = lin(v.fogColor[k]); u.shadowTint[k] = v.shadowTint[k];
                                  u.gradeShadow[k] = v.shadowGrade[k]; u.gradeHigh[k] = v.highlightGrade[k]; }
    u.sunColor[3] = v.sunGlow;
    u.fogA[0] = v.fogDensity; u.fogA[1] = v.fogHeightFalloff; u.fogA[3] = v.fogMax;
    u.shadowP[0] = v.shadowStrength; u.shadowP[1] = sceneryShadows ? 10 : 6; u.shadowP[2] = 0.75f / SHADOW_SIZE;
    u.ssrP[0] = v.reflAmount; u.ssrP[1] = v.reflRoughness; u.ssrP[2] = 9000; u.ssrP[3] = v.wetness;
    u.emiP[0] = v.emissiveGain; u.emiP[1] = v.fresnelMax; u.emiP[2] = v.wetDarken; u.emiP[3] = v.reflFloor;
    u.scatterP[0] = v.scatter; u.scatterP[1] = v.vignette; u.scatterP[2] = v.grain; u.scatterP[3] = v.highlightWhite;
    u.hdrP[0] = v.skyExpand; u.hdrP[2] = v.surfaceExpand;
    u.bloomP[0] = v.bloomThreshold; u.bloomP[1] = 0.5f; u.bloomP[2] = v.bloomIntensity;
    u.gradeP[0] = v.exposure; u.gradeP[1] = v.contrast; u.gradeP[2] = v.saturation; u.gradeP[3] = 0.2f;
    u.taaP[0] = 0.9f; u.taaP[1] = in->shownFields; u.taaP[2] = L->historyValid ? 1.0f : 0.0f;
    u.mbP[0] = SHUTTER * blurScale; u.mbP[1] = BLUR_MAX_PIXELS * (blurScale > 1 ? blurScale : 1) * (float)H / 1440;
    int flags = FLAG_TAA | FLAG_BLOOM;
    if (oneView) flags |= FLAG_FOG;
    else u.sunColor[3] = 0;
    if (shadows) flags |= FLAG_SHADOWS;
    if (v.wetness > 0 && oneView) flags |= FLAG_REFLECTIONS;
    if (prev) flags |= FLAG_MOTION;
    /* RUSH_LOOK_OFF=shadows,ssr,fog,taa,motion,bloom (dev, comparison frames): those effects off */
    const char *off = getenv("RUSH_LOOK_OFF");
    if (off) {
        static const char *names[6] = { "shadows", "ssr", "fog", "taa", "motion", "bloom" };
        for (int k = 0; k < 6; k++) if (strstr(off, names[k])) flags &= ~(1 << k);
    }
    u.flags[0] = flags;
    const char *dbg = getenv("RUSH_LOOK_DEBUG");
    u.flags[1] = dbg && strcmp(dbg, "motion") == 0;
    u.misc[0] = (float)L->frameNumber;
    u.misc[1] = (float)road.nlights;
    u.misc[2] = rebuild ? 1.0f : 0.0f;
    memcpy(u.lightP, road.light, sizeof u.lightP); memcpy(u.lightC, road.lightColour, sizeof u.lightC);
    if (road.count) {
        memcpy(u.relToTrack, road.relToTrack, sizeof u.relToTrack);
        u.roadP[0] = (float)road.count; u.roadP[1] = 9.84f; u.roadP[2] = 1; u.roadP[3] = 0.8f;   /* the asphalt's 3 m tile, in feet */
        memcpy(u.roadBox, road.box, sizeof u.roadBox); memcpy(u.roadDir, road.dir, sizeof u.roadDir);
    }
    glBindBuffer(GL_UNIFORM_BUFFER, L->ubo);
    glBufferData(GL_UNIFORM_BUFFER, sizeof u, &u, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, L->ubo);

    /* the post-processing passes */
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glBindVertexArray(L->emptyVao);
    int W2 = (W + 1) / 2, H2 = (H + 1) / 2;
    bind_tex(UNIT_SCENE, GL_TEXTURE_2D, L->color.tex);
    bind_tex(UNIT_DEPTH, GL_TEXTURE_2D, L->depthTex.tex);
    bind_tex(UNIT_NORMAL, GL_TEXTURE_2D, L->normal.tex);
    bind_tex(UNIT_MOTION, GL_TEXTURE_2D, L->motion.tex);
    bind_tex(UNIT_SHADOW, GL_TEXTURE_2D, L->shadow.tex);
    bind_tex(UNIT_ENV, GL_TEXTURE_CUBE_MAP, hle_env_ready(r) ? r->env.cube : r->env.black);
    bind_tex(UNIT_ROAD, GL_TEXTURE_2D, road.count ? road.tex : 0);
    if (flags & FLAG_REFLECTIONS) {
        stage_begin(L);
        glUseProgram(L->post[POST_SSR]);
        draw_into(&L->refl, W2, H2);
        glUseProgram(L->post[POST_BLUR]);
        glUniform2f(L->dirLoc, 1, 0); bind_tex(UNIT_SRC, GL_TEXTURE_2D, L->refl.tex); draw_into(&L->reflB, W2, H2);
        glUniform2f(L->dirLoc, 0, (float)v.reflStretch); bind_tex(UNIT_SRC, GL_TEXTURE_2D, L->reflB.tex); draw_into(&L->refl, W2, H2);
        stage_end(L, "reflections");
    }
    stage_begin(L);
    bind_tex(UNIT_REFL, GL_TEXTURE_2D, L->refl.tex);
    bind_tex(UNIT_SCATTER, GL_TEXTURE_2D, L->bloomUp[2].tex);   /* last frame's: this frame's bloom comes after the light; it sums 4 levels (the shader takes a quarter, and caps it, so the loop
                                                                  through the next frame's bloom stays well below a gain of 1) */
    glUseProgram(L->post[POST_LIGHT]);
    draw_into(&L->hdrA, W, H);
    stage_end(L, "light");
    const Target *curT = &L->hdrA;
    stage_begin(L);
    int wr = L->frameNumber & 1;
    bind_tex(UNIT_SRC, GL_TEXTURE_2D, L->hdrA.tex);
    bind_tex(UNIT_HIST, GL_TEXTURE_2D, L->hist[!wr].tex);
    glUseProgram(L->post[POST_TAA]);
    draw_into(&L->hist[wr], W, H);
    L->historyValid = 1;
    curT = &L->hist[wr];
    stage_end(L, "TAA");
    if (flags & FLAG_MOTION) {
        stage_begin(L);
        bind_tex(UNIT_SRC, GL_TEXTURE_2D, curT->tex);
        glUseProgram(L->post[POST_MOTION]);
        draw_into(&L->hdrB, W, H);
        curT = &L->hdrB;
        stage_end(L, "motion blur");
    }
    stage_begin(L);
    bind_tex(UNIT_SRC, GL_TEXTURE_2D, curT->tex);
    glUseProgram(L->post[POST_PREFILTER]);
    draw_into(&L->bloom[0], L->bloom[0].w, L->bloom[0].h);
    GLint downDir = glGetUniformLocation(L->post[POST_DOWN], "u_dir"), upDir = glGetUniformLocation(L->post[POST_UP], "u_dir");
    glUseProgram(L->post[POST_DOWN]);
    for (int k = 1; k < BLOOM_LEVELS; k++) {
        bind_tex(UNIT_SRC, GL_TEXTURE_2D, L->bloom[k - 1].tex);
        glUniform2f(downDir, (float)L->bloom[k].w, (float)L->bloom[k].h);
        draw_into(&L->bloom[k], L->bloom[k].w, L->bloom[k].h);
    }
    glUseProgram(L->post[POST_UP]);
    for (int k = BLOOM_LEVELS - 2; k >= 0; k--) {
        bind_tex(UNIT_LOWER, GL_TEXTURE_2D, k == BLOOM_LEVELS - 2 ? L->bloom[k + 1].tex : L->bloomUp[k + 1].tex);
        bind_tex(UNIT_LEVEL, GL_TEXTURE_2D, L->bloom[k].tex);
        glUniform2f(upDir, (float)L->bloomUp[k].w, (float)L->bloomUp[k].h);
        draw_into(&L->bloomUp[k], L->bloomUp[k].w, L->bloomUp[k].h);
    }
    stage_end(L, "bloom");
    stage_begin(L);
    bind_tex(UNIT_SRC, GL_TEXTURE_2D, curT->tex);
    bind_tex(UNIT_BLOOM, GL_TEXTURE_2D, L->bloomUp[0].tex);
    glUseProgram(L->post[POST_TONEMAP]);
    draw_into(&L->output, W, H);
    stage_end(L, "tone map");

    /* into the framebuffer that was bound: the image, then the HUD */
    stage_begin(L);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)outFbo);
    glViewport(vp0[0], vp0[1], vp0[2], vp0[3]);
    bind_tex(UNIT_SRC, GL_TEXTURE_2D, L->output.tex);
    bind_tex(UNIT_DEPTH, GL_TEXTURE_2D, L->depthTex.tex);
    glUseProgram(L->post[POST_IMAGE]);
    glEnable(GL_DEPTH_TEST);   /* the scene's depth written with the image (GL skips depth writes with the test off) */
    glDepthFunc(GL_ALWAYS);
    glDepthMask(GL_TRUE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_DEPTH_TEST);
    for (int k = UNIT_ROAD; k >= 0; k--) bind_tex(k, k == UNIT_ENV ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D, 0);
    glBindVertexArray(0);
    glUseProgram(0);
    r->pass.filter = L->scene; r->pass.filterKeep = 0;
    hle_renderer_encode(r, f, W, H, verts);
    memset(&r->pass, 0, sizeof r->pass);
    stage_end(L, "HUD");
    stages_report(L);
    return 1;
}
