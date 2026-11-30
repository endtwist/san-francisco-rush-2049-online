/* Rush2049-Win/src/hle_shaders.c — GLSL 330 core (and, with the web host's prelude, GLSL ES 3.00) port of
 * Rush2049-Mac/Sources/RenderHLE/RHLEShaders.swift (prelude + draw-list
 * vertex shader + uber combiner).
 *
 * Only the UBER combiner is ported: RHLECombinersGen.swift's specialised
 * per-key functions are a Metal performance optimisation that computes the
 * same (A-B)*C+D. rhle_fs_fill / rhle_fs_copy are covered by the uber
 * function's cycle-type branches (cyc 3 / cyc 2), exactly as in the Swift.
 * The GLB-substitute vertex shader (rhle_vs_glb) is a second program with the
 * same fragment shader (hle_shaders_glb_program).
 *
 * Metal -> GL notes:
 *  - Metal clip z is 0..w (NDC 0..1); the RDLF vertex already holds
 *    z' = (z+w)/2 for that convention. GL's NDC z is -1..1, so the vertex
 *    shader writes gl_Position.z = 2 z' - w: with the default glDepthRange
 *    (0, 1) the window depth is then z'/w, the value Metal produces.
 *  - setDepthClipMode(.clamp) -> GL_DEPTH_CLAMP (no near/far clipping). WebGL 2 without EXT_depth_clamp
 *    (RUSH_DEPTH_CLAMP_IN_SHADER): clip z = 0, so nothing is clipped at near / far, and the fragment depth is
 *    computed as z'/w from a perspective-correct z' and gl_FragCoord.w (FRAG_Z); out_depth clamps it to 0..1.
 *  - [[depth(any)]] -> gl_FragDepth (window depth 0..1, as Metal's
 *    in.pos.z / misc.y prim depth). in.pos.z -> gl_FragCoord.z.
 *  - setDepthBias(-4, slopeScale: -1) for decals: a fragment that writes
 *    depth bypasses glPolygonOffset, so the bias is applied in the shader
 *    (ext.x = decal): depth - (max |dz/dx|,|dz/dy| + 4 * 2^-24).
 *  - discard_fragment() -> discard; dfdx/dfdy -> dFdx/dFdy (only lengths
 *    are used, so GL's y-up window does not matter).
 *  - t.sample(s, uv) -> textureGrad with the derivatives of st taken in
 *    uniform control flow (TEXLOD picks the tile per fragment; implicit
 *    derivatives there are undefined in GLSL).
 *  - Textures: rows are uploaded top row first, so uv (0,0) is the first
 *    texel row in both APIs; no flip. */
#include "hle_internal.h"

#include <stdlib.h>
#include <string.h>

#define HLE_DRAWU_BLOCK \
"layout(std140) uniform DrawU {\n" \
"    ivec4 c0; ivec4 c1;     // colour combiner a,b,c,d (cycle 0 / cycle 1)\n" \
"    ivec4 a0; ivec4 a1;     // alpha combiner\n" \
"    vec4 prim; vec4 env; vec4 fogc; vec4 blendc; vec4 fill;\n" \
"    vec4 tile[8];           // per tile: shift factor s,t ; uls, ult (texels)\n" \
"    vec4 tsize[8];          // per tile: W, H, bilinear, sampled\n" \
"    ivec4 mode;             // cycle type, kind, alpha compare, cycle-0 blender in shader\n" \
"    ivec4 bl0;              // blender cycle 0: P, A, M, B\n" \
"    ivec4 bl1;              // final blender:   P, A, M, B\n" \
"    ivec4 lod;              // TEXLOD on, max level, alpha to coverage (high quality), -\n" \
"    vec4 misc;              // prim lod frac, prim depth (<0: none), final blend in shader, target px per fb px\n" \
"    ivec4 ext;              // GL port: x = decal (depth bias)\n" \
"    vec4 xf;                // GL port: x' = x * xf.x + xf.y * w (4:3 squeeze / widescreen race layout)\n" \
"    vec4 fogp;              // per-pixel fog (high quality): x > 0.5 on, y mul, z ofs\n" \
"    vec4 refl;              // car paint reflection (high quality): x mode (0 off, 1 GLB body, 2 N64 SHEEN shell), y strength, z F0, w mip\n" \
"    vec4 eye;               // the camera's position in the draw list's world space; w: the environment's top mip level\n" \
"    vec4 camRight; vec4 camUp; vec4 camFwd;   // the camera's axes; camRight.w / camUp.w: 1 / (512 * the shell's texgen scale)\n" \
"    vec4 look;              // the look's scene pass (hle_look.c): x colour gain, y material (1 car, 2 world, 3 sky), z writes normal / motion\n" \
"} u;\n"

/* The look's scene pass (hle_look.c; RHLEShaders RHLEViewU): compiled with RHLE_LOOK defined. The view transform after the placement:
 * kick = clip x / y scale and offset (FOV kick, shake), jitter = the TAA's sub-pixel offset (NDC), motion.xy = a GLB / smoothed call's
 * screen motion over 1/60 s (NDC), motion.z = 1: attribute 4 holds the vertex's position 1/60 s earlier. */
#define HLE_LOOK_VIEW \
"#ifdef RHLE_LOOK\n" \
"uniform vec4 u_viewKick, u_viewJitter, u_viewMotion;\n" \
"out vec4 v_lookCur, v_lookPrev;\n" \
"vec4 look_view(vec4 p) { p.xy = p.xy * u_viewKick.xy + u_viewKick.zw * p.w; return p; }\n" \
"#endif\n"

static const char *hle_vs_src =
"#ifdef RUSH_DEPTH_CLAMP_IN_SHADER\n"      /* no GL_DEPTH_CLAMP (WebGL 2 without EXT_depth_clamp): clip z = 0, the depth goes as v_zprime */
"out float v_zprime;\n"
"#endif\n"
HLE_DRAWU_BLOCK
"layout(location = 0) in vec4 a_pos;\n"     /* RDLF: f32 pos[4] (framebuffer clip, y up, z' = (z+w)/2) */
"layout(location = 1) in vec2 a_st;\n"      /* f32 st[2] */
"layout(location = 2) in vec4 a_rgba;\n"    /* u8 rgba[4], normalized */
"layout(location = 3) in vec3 a_world;\n"   /* f32 world[3]: the camera-relative world position (car reflections) */
"uniform mat4 u_faceVP;\n"                  /* the environment pass (hle_reflect.c): world -> the cube face's clip (Metal z 0..w) */
"uniform int u_envPass;\n"
HLE_LOOK_VIEW
"#ifdef RHLE_LOOK\n"
"layout(location = 4) in vec4 a_prevPos;\n"  /* the position 1/60 s earlier (framebuffer clip, as a_pos) */
"#endif\n"
"// centroid: on a multisampled target a pixel on a triangle's edge is shaded once for the samples it covers and its centre may\n"
"// lie outside the triangle; interpolated there, st ran past the edge (a clamped texture's clear border) and blended edges came\n"
"// out as dark specks. Single-sample: the centroid is the pixel centre, as before.\n"
"// v_st_center: st at the pixel centre, for the derivatives. Derivatives of the centroid st are wrong in the quads on a\n"
"// triangle's edge (each pixel's st is taken at a different point), the level of detail spiked there, and a mipmapped texture\n"
"// was sampled from a tiny level along every edge: a dark line along the diagonal of a quad and dots along its sides.\n"
"centroid out vec2 v_st;\n"
"centroid out vec4 v_shade;\n"
"out vec2 v_st_center;\n"
"centroid out vec3 v_wpos;\n"
"centroid out vec3 v_wnrm;\n"
"void main() {\n"
"    vec4 p = a_pos;\n"
"    p.x = p.x * u.xf.x + u.xf.y * p.w;\n"
"    if (u_envPass != 0) {\n"
"        p = u_faceVP * vec4(a_world, 1.0);\n"
"        p.y = -p.y;\n"                    /* a GL cube face's row 0 is its texel row 0 at window y 0 (Metal: at NDC y +1) */
"    }\n"
"#ifdef RHLE_LOOK\n"
"    p = look_view(p);\n"
"    v_lookCur = p;\n"
"    if (u_viewMotion.z > 0.5) {\n"
"        v_lookPrev = a_prevPos;\n"
"        v_lookPrev.x = v_lookPrev.x * u.xf.x + u.xf.y * v_lookPrev.w;\n"
"        v_lookPrev = look_view(v_lookPrev);\n"
"    } else {\n"
"        v_lookPrev = p;\n"
"        v_lookPrev.xy -= u_viewMotion.xy * p.w;\n"
"    }\n"
"    p.xy += u_viewJitter.xy * p.w;\n"
"#endif\n"
"#ifdef RUSH_DEPTH_CLAMP_IN_SHADER\n"
"    v_zprime = p.z;\n"                    /* window depth z'/w = v_zprime * gl_FragCoord.w (FRAG_Z); no near / far clipping */
"    p.z = 0.0;\n"
"#else\n"
"    p.z = 2.0 * p.z - p.w;\n"              /* Metal 0..w clip z -> GL -w..w (window depth stays z'/w) */
"#endif\n"
"    gl_Position = p;\n"
"    v_st = a_st;\n"
"    v_st_center = a_st;\n"
"    v_shade = a_rgba;\n"
"    v_wpos = a_world;\n"
"    v_wnrm = vec3(0.0);\n"
"}\n";

/* GLB substitute (RHLEShaders.swift rhle_vs_glb): object-space vertex through the call's MV * P * framebuffer viewport (one
 * composite), shade = COLOR_0, or lit by the call's lights (same model as the interpreter), fog alpha like the RSP. The output
 * position follows the draw-list shader's conventions (Metal 0..w clip z, widescreen squeeze). */
static const char *hle_vs_glb_src =
"#ifdef RUSH_DEPTH_CLAMP_IN_SHADER\n"
"out float v_zprime;\n"
"#endif\n"
"layout(location = 0) in vec3 a_pos;\n"
"layout(location = 1) in vec2 a_uv;\n"
"layout(location = 2) in vec4 a_rgba;\n"
"layout(location = 3) in vec3 a_normal;\n"
"uniform mat4 u_mvpf;          // object -> framebuffer clip\n"
"uniform mat4 u_mv;            // object -> world (normals: upper 3x3)\n"
"uniform vec4 u_factor;        // baseColorFactor\n"
"uniform vec4 u_lightCol[3];   // lights then ambient (0..255)\n"
"uniform vec4 u_lightDir[3];\n"
"uniform ivec4 u_flags;        // x: use COLOR_0, y: lit, z: fog, w: nlights\n"
"uniform vec4 u_fog;           // mul, ofs, x scale (4:3 squeeze or race layout), x offset (race layout)\n"
HLE_LOOK_VIEW
"centroid out vec2 v_st;\n"
"centroid out vec4 v_shade;\n"
"out vec2 v_st_center;\n"
"centroid out vec3 v_wpos;     // world position (MV * position): reflections\n"
"centroid out vec3 v_wnrm;     // world normal (0: the GLB has none)\n"
"void main() {\n"
"    vec4 clip = u_mvpf * vec4(a_pos, 1.0);\n"
"    vec4 p = clip;\n"
"    p.x = p.x * u_fog.z + u_fog.w * p.w;\n"
"#ifdef RHLE_LOOK\n"
"    p = look_view(p);\n"
"    v_lookCur = p;\n"
"    v_lookPrev = p;\n"
"    v_lookPrev.xy -= u_viewMotion.xy * p.w;\n"
"    p.xy += u_viewJitter.xy * p.w;\n"
"#endif\n"
"#ifdef RUSH_DEPTH_CLAMP_IN_SHADER\n"
"    v_zprime = p.z;\n"
"    p.z = 0.0;\n"
"#else\n"
"    p.z = 2.0 * p.z - p.w;\n"
"#endif\n"
"    gl_Position = p;\n"
"    v_st = a_uv;\n"
"    v_st_center = a_uv;\n"
"    v_wpos = (u_mv * vec4(a_pos, 1.0)).xyz;\n"
"    v_wnrm = (u_mv * vec4(a_normal, 0.0)).xyz;\n"
"    vec4 c = vec4(1.0);\n"
"    if (u_flags.x != 0) c = a_rgba;\n"
"    if (u_flags.y != 0) {\n"
"        vec3 nw = normalize((u_mv * vec4(a_normal, 0.0)).xyz);\n"
"        vec3 col = u_lightCol[min(u_flags.w, 2)].rgb;\n"
"        for (int l = 0; l < 2; l++) if (l < u_flags.w) col += max(dot(nw, u_lightDir[l].xyz), 0.0) * u_lightCol[l].rgb;\n"
"        c.rgb = clamp(col / 255.0, 0.0, 1.0);\n"
"    }\n"
"    c *= u_factor;\n"
"    if (u_flags.z != 0 && clip.w != 0.0) {\n"
"        // the RSP fog uses the N64 clip z/w (before the framebuffer z remap)\n"
"        float zw = (2.0 * clip.z - clip.w) / clip.w;\n"
"        if (clip.w < 0.0) zw = -zw;\n"
"        c.a = clamp(zw * u_fog.x + u_fog.y, 0.0, 255.0) / 255.0;\n"
"    }\n"
"    v_shade = c;\n"
"}\n";

static const char *hle_fs_src =
"#ifdef RUSH_DEPTH_CLAMP_IN_SHADER\n"
"in float v_zprime;\n"
"#define FRAG_Z (v_zprime * gl_FragCoord.w)\n"   /* perspective-correct z' times the interpolated 1/w: z'/w, linear in screen space */
"#else\n"
"#define FRAG_Z gl_FragCoord.z\n"
"#endif\n"
HLE_DRAWU_BLOCK

"uniform sampler2D x0; uniform sampler2D x1; uniform sampler2D x2; uniform sampler2D x3;\n"
"uniform sampler2D x4; uniform sampler2D x5; uniform sampler2D x6; uniform sampler2D x7;\n"
"centroid in vec2 v_st;\n"
"centroid in vec4 v_shade;\n"
"in vec2 v_st_center;\n"
"centroid in vec3 v_wpos;\n"
"centroid in vec3 v_wnrm;\n"
"uniform samplerCube u_envmap;\n"          /* unit 8: the environment around the player's car (hle_reflect.c), else a black cube */
"layout(location = 0) out vec4 o_color;\n"
"#ifdef RHLE_LOOK\n"
"in vec4 v_lookCur, v_lookPrev;\n"
"layout(location = 1) out vec4 o_normal;\n"   /* the look's normal target: world normal * 0.5 + 0.5 */
"layout(location = 2) out vec4 o_motion;\n"   /* the look's motion target: uv motion over 1/60 s (GL: y up), material */
"#endif\n"
"\n"
"vec2 g_dsx, g_dsy;       // dFdx/dFdy(st) at the pixel centre, uniform control flow\n"
"float g_zslope;          // max |dz/dx|, |dz/dy| (decal bias)\n"
"float g_alpha_width;     // fwidth of the combined alpha (alpha to coverage), uniform control flow\n"
"vec3 g_wpos_dx, g_wpos_dy;   // dFdx/dFdy(world position): the triangle's normal for the reflections, uniform control flow\n"
"\n"
"vec4 sample_tile(sampler2D t, vec2 st, vec4 tile, vec4 tsize) {\n"
"    if (tsize.w < 0.5) return vec4(0.0);\n"
"    vec2 tc = st * tile.xy - tile.zw;            // shifted, minus uls/ult\n"
"    if (tsize.z > 0.5) tc += 0.5;                // bilinear: N64 texel centres at integers\n"
"    vec2 k = tile.xy / tsize.xy;\n"
"    return textureGrad(t, tc / tsize.xy, g_dsx * k, g_dsy * k);\n"
"}\n"
"\n"
"vec4 tile_k(int k, vec2 st) {\n"
"    switch (k) {\n"
"        case 0: return sample_tile(x0, st, u.tile[0], u.tsize[0]);\n"
"        case 1: return sample_tile(x1, st, u.tile[1], u.tsize[1]);\n"
"        case 2: return sample_tile(x2, st, u.tile[2], u.tsize[2]);\n"
"        case 3: return sample_tile(x3, st, u.tile[3], u.tsize[3]);\n"
"        case 4: return sample_tile(x4, st, u.tile[4], u.tsize[4]);\n"
"        case 5: return sample_tile(x5, st, u.tile[5], u.tsize[5]);\n"
"        case 6: return sample_tile(x6, st, u.tile[6], u.tsize[6]);\n"
"        default: return sample_tile(x7, st, u.tile[7], u.tsize[7]);\n"
"    }\n"
"}\n"
"\n"
"// TEXEL0/TEXEL1. With G_TL_LOD (two-cycle) the RDP picks the tile pair\n"
"// from the level of detail: texels per pixel at NATIVE resolution\n"
"// (misc.w = target px per fb px; dFdx is per target px).\n"
"void rhle_texels(vec2 st, out vec4 t0, out vec4 t1, out float lodfrac, bool need0, bool need1) {\n"
"    lodfrac = 1.0;\n"
"    if (u.lod.x != 0) {\n"
"        vec2 dx = g_dsx * u.misc.w, dy = g_dsy * u.misc.w;   // texels per native px\n"
"        float l = max(max(length(dx), length(dy)), 1e-6);\n"
"        int lvl = 0;\n"
"        float frac = 0.0;\n"
"        if (l >= 1.0) {\n"
"            float lg = log2(l);\n"
"            lvl = min(int(floor(lg)), u.lod.y);\n"
"            frac = (lvl >= u.lod.y) ? 1.0 : clamp(l / exp2(float(lvl)) - 1.0, 0.0, 1.0);\n"
"        }\n"
"        int l1 = min(lvl + 1, u.lod.y);\n"
"        t0 = tile_k(lvl, st);\n"
"        t1 = tile_k(l1, st);\n"
"        lodfrac = frac;\n"
"    } else {\n"
"        t0 = need0 ? sample_tile(x0, st, u.tile[0], u.tsize[0]) : vec4(0.0);\n"
"        t1 = need1 ? sample_tile(x1, st, u.tile[1], u.tsize[1]) : vec4(0.0);\n"
"    }\n"
"}\n"
"\n"
"vec3 bl_pm(int sel, vec4 inc) {\n"
"    if (sel == 0) return inc.rgb;\n"
"    if (sel == 2) return u.blendc.rgb;\n"
"    if (sel == 3) return u.fogc.rgb;\n"
"    return vec3(0.0);   // MEM handled by fixed-function blending\n"
"}\n"
"float bl_a(int sel, vec4 inc, vec4 shade) {\n"
"    if (sel == 0) return inc.a;\n"
"    if (sel == 1) return u.fogc.a;\n"
"    if (sel == 2) return shade.a;\n"
"    return 0.0;\n"
"}\n"
"float bl_b(int sel, float a) {\n"
"    if (sel == 0) return 1.0 - a;\n"
"    if (sel == 2) return 1.0;\n"
"    if (sel == 1) return 1.0;     // MEM alpha (fb alpha is coverage; ~1)\n"
"    return 0.0;\n"
"}\n"
"\n"
"// [[depth(any)]] output: prim depth or the fragment's own, decal bias (GL port)\n"
"void out_depth(float zpos) {\n"
"    float z = (u.misc.y >= 0.0) ? u.misc.y : zpos;\n"
"    if (u.ext.x != 0) z -= g_zslope + 4.0 / 16777216.0;\n"
"    gl_FragDepth = clamp(z, 0.0, 1.0);\n"
"}\n"
"\n"
"// Alpha compare, blender cycle 0 (two-cycle fog), final blender.\n"
"void rhle_finish(vec4 cmb, vec4 shade, float zpos) {\n"
"    // alpha compare: 1 = threshold vs blend alpha, 2 = coverage-from-alpha (tex edge)\n"
"    float coverage = 1.0;\n"
"    if (u.lod.z != 0) {\n"
"        // high quality, multisampled (GL_SAMPLE_ALPHA_TO_COVERAGE): the alpha test as a coverage ramp one pixel wide\n"
"        float cut = (u.mode.z == 1) ? max(u.blendc.a, 1.0 / 255.0) : 0.5;\n"
"        coverage = clamp((cmb.a - cut) / max(g_alpha_width, 1.0 / 255.0) + 0.5, 0.0, 1.0);\n"
"        if (coverage <= 0.0) discard;\n"
"    } else {\n"
"        if (u.mode.z == 1 && cmb.a < max(u.blendc.a, 1.0 / 255.0)) discard;\n"
"        if (u.mode.z == 2 && cmb.a < 0.5) discard;\n"
"    }\n"
"    if (u.mode.x == 2 && cmb.a < 0.5) discard;\n"
"    out_depth(zpos);\n"
"    vec4 inc = cmb;\n"
"    if (u.mode.w == 1) {\n"
"        float a = bl_a(u.bl0.y, inc, shade);\n"
"        float b = bl_b(u.bl0.w, a);\n"
"        inc.rgb = bl_pm(u.bl0.x, inc) * a + bl_pm(u.bl0.z, inc) * b;\n"
"    }\n"
"    if (u.misc.z > 0.5) {                                   // final blend fully in shader\n"
"        float a = bl_a(u.bl1.y, inc, shade);\n"
"        float b = bl_b(u.bl1.w, a);\n"
"        o_color = vec4(bl_pm(u.bl1.x, inc) * a + bl_pm(u.bl1.z, inc) * b, coverage);\n"
"    } else {\n"
"        // P*A + MEM*B via fixed-function blending: rgb = P, alpha = A\n"
"        o_color = vec4(bl_pm(u.bl1.x, inc), bl_a(u.bl1.y, inc, shade));\n"
"    }\n"
"#ifdef RHLE_LOOK\n"
"    // the normal (the GLB's, else the triangle's, turned toward the eye at the origin) and the motion; alpha 0 (a draw that is not a\n"
"    // surface) leaves the targets as they are under the alpha / additive blend\n"
"    vec3 n = dot(v_wnrm, v_wnrm) > 1e-8 ? v_wnrm : cross(g_wpos_dx, g_wpos_dy);\n"
"    n = dot(n, n) > 1e-20 ? normalize(n) : vec3(0.0, 1.0, 0.0);\n"
"    if (dot(n, v_wpos) > 0.0) n = -n;\n"
"    vec2 motion = vec2(0.0);\n"
"    if (v_lookPrev.w > 0.0 && v_lookCur.w > 0.0) motion = (v_lookCur.xy / v_lookCur.w - v_lookPrev.xy / v_lookPrev.w) * 0.5;\n"
"    o_normal = vec4(n * 0.5 + 0.5, u.look.z);\n"
"    o_motion = vec4(motion, u.look.y, u.look.z);\n"
"    o_color.rgb *= u.look.x;\n"
"#endif\n"
"}\n"
"\n"
"// The environment in direction r at mip level `mip` (RHLEShaders rhle_environment). The cube is cleared to transparent black and every\n"
"// texel the frame drew has alpha 1, so a level's rgb / a is the average of the drawn texels under it; where the frame drew nothing,\n"
"// the average of everything drawn (the six faces' 1 x 1 levels, weighted by their coverage).\n"
"vec3 rhle_environment(vec3 r, float mip) {\n"
"    float top = u.eye.w;\n"
"    vec4 all = textureLod(u_envmap, vec3(1.0, 0.0, 0.0), top) + textureLod(u_envmap, vec3(-1.0, 0.0, 0.0), top)\n"
"             + textureLod(u_envmap, vec3(0.0, 1.0, 0.0), top) + textureLod(u_envmap, vec3(0.0, -1.0, 0.0), top)\n"
"             + textureLod(u_envmap, vec3(0.0, 0.0, 1.0), top) + textureLod(u_envmap, vec3(0.0, 0.0, -1.0), top);\n"
"    vec3 average = all.rgb / max(all.a, 1e-4);\n"
"    vec4 e = textureLod(u_envmap, r, mip);\n"
"    vec3 drawn = e.rgb / max(e.a, 1.0 / 255.0);\n"
"    return mix(average, drawn, smoothstep(0.0, 0.6, e.a));\n"
"}\n"
"\n"
"// Car paint reflection (RHLEShaders rhle_reflect). Mode 1, a GLB car body: its interpolated world normal, the environment mixed into\n"
"// the paint by Fresnel, faded where the normal disagrees with the triangle's. Mode 2, an N64 car's SHEEN shell: its texgen st is\n"
"// the normal in the camera's lookat axes; the layer's colour becomes the reflected environment, its alpha (the game's sheen\n"
"// strength) is kept, raised a little at grazing angles. Fresnel capped at 0.25; faded at the silhouette (the triangle's own\n"
"// normal seen edge on) and, in mode 2, at the rim of the sphere map, where the lookat normal says little.\n"
"vec4 rhle_reflect(vec4 cmb, vec2 st) {\n"
"    if (u.refl.x < 0.5) return cmb;\n"
"    vec3 v = normalize(v_wpos - u.eye.xyz);\n"
"    vec3 ng = cross(g_wpos_dx, g_wpos_dy);\n"
"    float trust = 1.0;\n"
"    bool hasTriangleNormal = dot(ng, ng) > 1e-20;\n"
"    if (hasTriangleNormal) {\n"
"        ng = normalize(ng);\n"
"        if (dot(ng, v) > 0.0) ng = -ng;\n"
"        trust = smoothstep(0.1, 0.4, -dot(ng, v));\n"
"    }\n"
"    vec3 n;\n"
"    if (u.refl.x < 1.5) {\n"
"        if (dot(v_wnrm, v_wnrm) < 1e-8) return cmb;\n"
"        n = normalize(v_wnrm);\n"
"        if (dot(n, v) > 0.0) n = -n;\n"
"        if (hasTriangleNormal) trust *= smoothstep(0.5, 0.85, dot(n, ng));\n"
"    } else {\n"
"        vec2 l = clamp(st * vec2(u.camRight.w, u.camUp.w) - 1.0, -1.0, 1.0);\n"
"        float l2 = dot(l, l);\n"
"        float nz = sqrt(max(0.0, 1.0 - l2));\n"
"        n = normalize(l.x * u.camRight.xyz + l.y * u.camUp.xyz - nz * u.camFwd.xyz);\n"
"        if (dot(n, v) > 0.0) n = -n;\n"
"        trust *= 1.0 - smoothstep(0.8, 0.97, l2);\n"
"    }\n"
"    vec3 env = rhle_environment(reflect(v, n), u.refl.w);\n"
"    float f = min(u.refl.z + (1.0 - u.refl.z) * pow(1.0 - clamp(-dot(n, v), 0.0, 1.0), 5.0), 0.25);\n"
"    if (u.refl.x < 1.5) return vec4(mix(cmb.rgb, env, clamp(f * u.refl.y * trust, 0.0, 1.0)), cmb.a);\n"
"    return vec4(env, clamp(cmb.a * trust * (1.0 + f * u.refl.y), 0.0, 1.0));\n"
"}\n"
"\n"
"vec3 cin(int sel, int slot, vec4 cmb, vec4 t0, vec4 t1, vec4 shade, float lodf) {\n"
"    // slot 0 = A, 1 = B, 2 = C, 3 = D (gbi.h G_CCMUX_*)\n"
"    switch (sel) {\n"
"        case 0: return cmb.rgb;\n"
"        case 1: return t0.rgb;\n"
"        case 2: return t1.rgb;\n"
"        case 3: return u.prim.rgb;\n"
"        case 4: return shade.rgb;\n"
"        case 5: return u.env.rgb;\n"
"        default: break;\n"
"    }\n"
"    if (slot == 0) { if (sel == 6) return vec3(1.0); return vec3(0.0); }     // 7 = noise -> 0\n"
"    if (slot == 1) { return vec3(0.0); }                                       // CENTER/K4 unused\n"
"    if (slot == 2) {\n"
"        switch (sel) {\n"
"            case 6: return vec3(1.0);            // SCALE (chroma key, unused)\n"
"            case 7: return vec3(cmb.a);\n"
"            case 8: return vec3(t0.a);\n"
"            case 9: return vec3(t1.a);\n"
"            case 10: return vec3(u.prim.a);\n"
"            case 11: return vec3(shade.a);\n"
"            case 12: return vec3(u.env.a);\n"
"            case 13: return vec3(lodf);           // LOD fraction\n"
"            case 14: return vec3(u.misc.x);       // PRIM LOD fraction\n"
"            default: break;\n"
"        }\n"
"        return vec3(0.0);\n"
"    }\n"
"    if (sel == 6) return vec3(1.0);\n"
"    return vec3(0.0);\n"
"}\n"
"\n"
"float ain(int sel, int slot, vec4 cmb, vec4 t0, vec4 t1, vec4 shade, float lodf) {\n"
"    if (slot == 2) {\n"
"        switch (sel) {\n"
"            case 0: return lodf;          // LOD fraction\n"
"            case 1: return t0.a;\n"
"            case 2: return t1.a;\n"
"            case 3: return u.prim.a;\n"
"            case 4: return shade.a;\n"
"            case 5: return u.env.a;\n"
"            case 6: return u.misc.x;\n"
"            default: break;\n"
"        }\n"
"        return 0.0;\n"
"    }\n"
"    switch (sel) {\n"
"        case 0: return cmb.a;\n"
"        case 1: return t0.a;\n"
"        case 2: return t1.a;\n"
"        case 3: return u.prim.a;\n"
"        case 4: return shade.a;\n"
"        case 5: return u.env.a;\n"
"        case 6: return 1.0;\n"
"        default: break;\n"
"    }\n"
"    return 0.0;\n"
"}\n"
"\n"
"vec4 combine(ivec4 c, ivec4 a, vec4 cmb, vec4 t0, vec4 t1, vec4 shade, float lodf) {\n"
"    vec3 rgb = (cin(c.x, 0, cmb, t0, t1, shade, lodf) - cin(c.y, 1, cmb, t0, t1, shade, lodf))\n"
"               * cin(c.z, 2, cmb, t0, t1, shade, lodf) + cin(c.w, 3, cmb, t0, t1, shade, lodf);\n"
"    float al = (ain(a.x, 0, cmb, t0, t1, shade, lodf) - ain(a.y, 1, cmb, t0, t1, shade, lodf))\n"
"               * ain(a.z, 2, cmb, t0, t1, shade, lodf) + ain(a.w, 3, cmb, t0, t1, shade, lodf);\n"
"    return clamp(vec4(rgb, al), 0.0, 1.0);\n"
"}\n"
"\n"
"// Uber combiner: any key, selectors from uniforms.\n"
"void main() {\n"
"    g_dsx = dFdx(v_st_center); g_dsy = dFdy(v_st_center);\n"
"    g_zslope = max(abs(dFdx(FRAG_Z)), abs(dFdy(FRAG_Z)));\n"
"    g_wpos_dx = dFdx(v_wpos); g_wpos_dy = dFdy(v_wpos);\n"
"    int cyc = u.mode.x;\n"
"    if (cyc == 3) {\n"
"        o_color = u.fill; out_depth(FRAG_Z);\n"
"#ifdef RHLE_LOOK\n"
"        o_normal = vec4(0.5, 1.0, 0.5, u.look.z); o_motion = vec4(0.0, 0.0, u.look.y, u.look.z);\n"
"#endif\n"
"        return;\n"
"    }\n"
"    vec4 t0, t1; float lodfrac;\n"
"    rhle_texels(v_st, t0, t1, lodfrac, true, true);\n"
"    vec4 shade = v_shade;\n"
"    if (u.fogp.x > 0.5) shade.a = clamp((2.0 * FRAG_Z - 1.0) * u.fogp.y + u.fogp.z, 0.0, 255.0) / 255.0;\n"   /* per-pixel fog */
"    vec4 cmb;\n"
"    if (cyc == 2) {\n"
"        cmb = t0;                                          // copy mode\n"
"    } else {\n"
"        cmb = combine(u.c0, u.a0, vec4(0.0), t0, t1, shade, lodfrac);\n"
"        if (cyc == 1) cmb = combine(u.c1, u.a1, cmb, t0, t1, shade, lodfrac);\n"
"    }\n"
"    g_alpha_width = fwidth(cmb.a);\n"
"    rhle_finish(rhle_reflect(cmb, v_st), shade, FRAG_Z);\n"
"}\n";

static GLuint program_with(const char *what, const char *vs, const char *fs)
{
    GLuint p = gl_program(what, vs, fs);
    if (!p) return 0;
    glUseProgram(p);
    static const char *names[8] = { "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7" };
    for (int k = 0; k < 8; k++) {
        GLint loc = glGetUniformLocation(p, names[k]);
        if (loc >= 0) glUniform1i(loc, k);
    }
    GLint envLoc = glGetUniformLocation(p, "u_envmap");
    if (envLoc >= 0) glUniform1i(envLoc, HLE_ENV_TEXTURE_UNIT);
    GLuint bi = glGetUniformBlockIndex(p, "DrawU");
    if (bi != GL_INVALID_INDEX) glUniformBlockBinding(p, bi, 0);
    glUseProgram(0);
    return p;
}

GLuint hle_shaders_program(void) { return program_with("hle", hle_vs_src, hle_fs_src); }
GLuint hle_shaders_glb_program(void) { return program_with("hle glb", hle_vs_glb_src, hle_fs_src); }

/* the same programs with RHLE_LOOK defined (the look's scene pass) */
static GLuint look_program(const char *what, const char *vs)
{
    static const char define[] = "#define RHLE_LOOK\n";
    char *v = malloc(sizeof define + strlen(vs)), *f = malloc(sizeof define + strlen(hle_fs_src));
    GLuint p = 0;
    if (v && f) {
        strcpy(v, define); strcat(v, vs);
        strcpy(f, define); strcat(f, hle_fs_src);
        p = program_with(what, v, f);
    }
    free(v); free(f);
    return p;
}
GLuint hle_shaders_look_program(void) { return look_program("hle look", hle_vs_src); }
GLuint hle_shaders_look_glb_program(void) { return look_program("hle look glb", hle_vs_glb_src); }

/* The look's shadow pass (RHLELookShaders rhle_vs_shadow / rhle_fs_shadow): the draw-list vertex's world position (or the GLB's
 * MV * position) through the sun's view-projection (Metal z 0..1 -> GL -1..1); the caster is its texture's opaque texels. */
static const char *hle_vs_shadow_src =
"layout(location = 1) in vec2 a_st;\n"
"layout(location = 3) in vec3 a_world;\n"
"uniform mat4 u_light;\n"
"out vec2 v_st;\n"
"void main() { vec4 p = u_light * vec4(a_world, 1.0); p.z = 2.0 * p.z - p.w; gl_Position = p; v_st = a_st; }\n";
static const char *hle_vs_shadow_glb_src =
"layout(location = 0) in vec3 a_pos;\n"
"layout(location = 1) in vec2 a_uv;\n"
"uniform mat4 u_light;\n"
"uniform mat4 u_mv;\n"
"out vec2 v_st;\n"
"void main() { vec4 p = u_light * (u_mv * vec4(a_pos, 1.0)); p.z = 2.0 * p.z - p.w; gl_Position = p; v_st = a_uv; }\n";
static const char *hle_fs_shadow_src =
HLE_DRAWU_BLOCK
"uniform sampler2D x0;\n"
"in vec2 v_st;\n"
"out vec4 o_color;\n"
"void main() {\n"
"    if (u.tsize[0].w > 0.5) {\n"
"        vec2 tc = v_st * u.tile[0].xy - u.tile[0].zw;\n"
"        if (u.tsize[0].z > 0.5) tc += 0.5;\n"
"        if (texture(x0, tc / u.tsize[0].xy).a < 0.5) discard;\n"
"    }\n"
"    o_color = vec4(0.0);\n"
"}\n";
GLuint hle_shaders_shadow_program(void) { return program_with("hle look shadow", hle_vs_shadow_src, hle_fs_shadow_src); }
GLuint hle_shaders_shadow_glb_program(void) { return program_with("hle look shadow glb", hle_vs_shadow_glb_src, hle_fs_shadow_src); }
