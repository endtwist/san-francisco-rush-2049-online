/* Rush2049-Win/src/hle_shaders.c — GLSL 330 core (and, with the web host's prelude, GLSL ES 3.00) port of
 * Rush2049-Mac/Sources/RenderHLE/RHLEShaders.swift (prelude + draw-list
 * vertex shader + uber combiner).
 *
 * Only the UBER combiner is ported: RHLECombinersGen.swift's specialised
 * per-key functions are a Metal performance optimisation that computes the
 * same (A-B)*C+D. rhle_fs_fill / rhle_fs_copy are covered by the uber
 * function's cycle-type branches (cyc 3 / cyc 2), exactly as in the Swift.
 * The GLB-substitute vertex shader (rhle_vs_glb) is a second program with the
 * same fragment shader (hle_shaders_glb_program). The volumetric forest's programs (hle_forest.c; RHLEForestShaders.swift):
 * rhle_vs_tree with the same fragment shader compiled with RHLE_TREE, and the trees' shadow pass.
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

/* The volumetric forest (hle_forest.c; RHLEForestShaders.swift, the same constants). ForestU: the forest draw's uniforms (binding 1). */
#define HLE_FOREST_BLOCK \
"layout(std140) uniform ForestU {\n" \
"    mat4 clip;              // world -> framebuffer clip\n" \
"    mat4 prevClip;          // world now -> framebuffer clip 1/60 s earlier\n" \
"    vec4 xform;             // x scale, x shift, prevClip valid, frame number\n" \
"    vec4 sun;               // toward the sun (world), strength\n" \
"    vec4 sunTint;           // rgb, diffuse wrap\n" \
"    vec4 sky;               // ambient from above, occlusion darkening\n" \
"    vec4 ground;            // ambient from below, back-light translucency\n" \
"    vec4 tile0;             // the draw's tile 0: shift factors, uls / ult\n" \
"    vec4 eye;               // the camera (world)\n" \
"    vec4 prevEye;           // the camera 1/60 s earlier\n" \
"    vec4 strip;             // a wall's understory: cut line t, ragged amplitude, darkening\n" \
"} F;\n"

/* the kinds of a tree mesh's vertices and their cut-outs */
#define HLE_TREE_KINDS \
"bool tree_is_cluster(float kind) { return (kind > 0.5 && kind < 1.5) || (kind > 3.5 && kind < 5.5); }\n" \
"bool tree_is_art_card(float kind) { return kind > 7.5 && kind < 8.5; }\n" \
"float tree_angle(vec2 v) { return v.x == 0.0 && v.y == 0.0 ? 0.0 : atan(v.y, v.x); }   // Metal's atan2(0, 0) = 0\n" \
"// the cut-out of a cluster or shell (signed: > 0 inside; card in [-1, 1] for a cluster): kind 1 a leaf cluster (round, lobed),\n" \
"// kind 4 a needle spray (wide, drooping, many points), kind 5 a pine's leader (tall, narrow), kind 2 a cone tier's ragged lower\n" \
"// edge (card.x around, card.y 0 at the apex .. 1 at the rim), others whole (kinds 6 and 7: a revolved shell, its core)\n" \
"float tree_mask(float kind, float seed, vec2 card) {\n" \
"    float s = seed * 6.2831853;\n" \
"    float a = tree_angle(card);\n" \
"    float leaf = 0.80 + 0.11 * sin(a * 5.0 + s) + 0.07 * sin(a * 9.0 + s * 2.7) + 0.04 * sin(a * 17.0 + s * 5.1) - length(card);\n" \
"    vec2 c = vec2(card.x, card.y + 0.18 * card.x * card.x);     // droops at its ends\n" \
"    float b = tree_angle(c);\n" \
"    float spray = 0.80 + 0.06 * sin(b * 5.0 + s) + 0.09 * abs(sin(b * 15.0 + s * 2.3)) + 0.07 * abs(sin(b * 31.0 + s * 4.1)) - 0.08\n" \
"                - length(c * vec2(0.9, 2.1));\n" \
"    float leader = 0.75 + 0.1 * sin(a * 9.0 + s) + 0.06 * sin(a * 15.0 + s * 1.9) - length(card * vec2(1.8, 0.95));\n" \
"    float u = card.x * 6.2831853;\n" \
"    float rim = 0.72 + 0.10 * sin(u * 7.0 + s) + 0.08 * abs(sin(u * 23.0 + s * 3.0)) + 0.05 * abs(sin(u * 53.0 + s * 1.7)) - card.y;\n" \
"    if (kind > 0.5 && kind < 1.5) return leaf;\n" \
"    if (kind > 5.5) return 1.0;\n" \
"    if (kind > 4.5) return leader;\n" \
"    if (kind > 3.5) return spray;\n" \
"    return kind > 1.5 && kind < 2.5 ? rim : 1.0;\n" \
"}\n"

#define HLE_LOOK_HASH \
"float look_hash(uvec2 p, uint s) {\n" \
"    uint h = p.x * 1973u + p.y * 9277u + s * 26699u + 0x9E37u;\n" \
"    h = (h ^ (h >> 13)) * 0x5bd1e995u; h ^= h >> 15; h *= 0x27d4eb2du; h ^= h >> 16;\n" \
"    return float(h & 0xFFFFFFu) / 16777216.0;\n" \
"}\n"

/* the model trees' fragment inputs and colour (RHLEForestModels tree_model_lit / tree_model_foliage, the same constants) */
#define HLE_TREE_MODEL_FS \
"uniform vec4 u_part;          // mesh: foliage, -, mixed, -; impostor: 1, mixed, tile size, bottom (model units)\n" \
"flat in vec3 v_crown;         // the crown's centre (world)\n" \
"flat in vec4 v_target;        // the foliage's palette colour, w: the model's mean foliage brightness\n" \
"flat in vec4 v_targetBark;    // the same for the bark\n" \
"flat in vec2 v_crownFade;     // the crown's radius (world), the level fade\n" \
"flat in vec4 v_views;         // impostors: the two nearest views and the blend toward the second\n" \
"flat in vec3 v_ax, v_ay, v_az;   // impostors: the model's axes (unit, world)\n" \
"vec3 g_model_normal;\n" \
"// colour: the texel recoloured toward the species' palette (foliage or bark), the game's vertex colours, the sun; foliage normals bent\n" \
"// toward the crown's sphere and darker inside it. n comes back as lit (the look's normal target).\n" \
"vec3 tree_model_lit(vec3 albedo, inout vec3 n, float foliage) {\n" \
"    vec3 toCentre = v_wpos - v_crown;\n" \
"    float dist = length(toCentre) / v_crownFade.x;\n" \
"    vec3 sphere = dist > 1e-4 ? toCentre / (dist * v_crownFade.x) : vec3(0.0, 1.0, 0.0);\n" \
"    n = normalize(mix(n, sphere, 0.6 * foliage));\n" \
"    float ao = mix(1.0, mix(0.8, 1.1, clamp(dist, 0.0, 1.0)), foliage);\n" \
"    vec3 L = F.sun.xyz;\n" \
"    float diffuse = clamp((dot(n, L) + F.sunTint.w) / (1.0 + F.sunTint.w), 0.0, 1.0);\n" \
"    vec3 ambient = mix(F.ground.rgb, F.sky.rgb, n.y * 0.5 + 0.5) * ao;\n" \
"    vec3 light = ambient + F.sunTint.rgb * (F.sun.w * (diffuse - 0.3));\n" \
"    // the palette's colour at the texel's own brightness (relative to the model's mean; foliage at 70% of its contrast), a tenth of\n" \
"    // the texel's own hue kept; foliage a quarter brighter (the models' crowns measured 20% darker than the game's cards)\n" \
"    vec4 target = mix(v_targetBark, v_target, foliage);\n" \
"    float rel = mix(1.0, dot(albedo, vec3(0.3, 0.59, 0.11)) / target.w, mix(1.0, 0.7, foliage));\n" \
"    vec3 tinted = mix(target.rgb * rel, albedo * (dot(target.rgb, vec3(0.3, 0.59, 0.11)) / target.w), 0.1);\n" \
"    return tinted * mix(1.0, 1.25, foliage) * v_shade.rgb * light;\n" \
"}\n" \
"// how much a texel is foliage: its material's (or the impostor mask's) say, and in a one-texture model (mixed) only where it is\n" \
"// greener than red (trunks are brown and keep the bark colour)\n" \
"float tree_model_foliage(float material, float mixed, vec3 albedo) {\n" \
"    return mixed > 0.5 ? material * smoothstep(-0.03, 0.03, albedo.g - albedo.r) : material;\n" \
"}\n"

/* a tree mesh's vertex (attributes 0-4) and its instance (attributes 5-11, one per instance), placed in the world */
#define HLE_TREE_VERTEX \
"layout(location = 0) in vec3 a_pos;        // texel units: x, z about the trunk, y up from the ground\n" \
"layout(location = 1) in vec3 a_normal;     // the canopy volume's normal\n" \
"layout(location = 2) in vec2 a_texel;      // the texel it samples\n" \
"layout(location = 3) in vec2 a_card;       // the card / shell coordinate of its cut-out\n" \
"layout(location = 4) in vec4 a_extra;      // ambient occlusion, kind, card seed, cluster half width\n" \
"layout(location = 5) in vec4 i_base;       // the tree's base (world), seed\n" \
"layout(location = 6) in vec4 i_axisX;      // world units per texel unit; w the level dissolve\n" \
"layout(location = 7) in vec4 i_axisY;\n" \
"layout(location = 8) in vec4 i_axisZ;\n" \
"layout(location = 9) in vec4 i_colourBottom;\n" \
"layout(location = 10) in vec4 i_colourTop;\n" \
"layout(location = 11) in vec4 i_canopy;    // canopy ellipsoid: centre height, vertical radius, horizontal radius; the tree's top\n" \
"layout(location = 12) in uvec4 i_cornersA; // a leafy tree's game cards' vertex colours (RGBA8, r low): bottom left, bottom right,\n" \
"layout(location = 13) in uvec4 i_cornersB; //   top left, top right in the card's s / t\n" \
"layout(location = 14) in vec4 i_secondCard; // its second game card: trunk point x, z (texel units from the base), angle\n" \
"struct TreeInstance { vec4 base, axisX, axisY, axisZ, colourBottom, colourTop, canopy; uvec4 cornersA, cornersB; vec4 secondCard; };\n" \
"vec3 tree_world(TreeInstance t, vec3 p) { return t.base.xyz + t.axisX.xyz * p.x + t.axisY.xyz * p.y + t.axisZ.xyz * p.z; }\n" \
"// a direction from the tree's texel space to the world (normals: the axes are orthogonal, scaled)\n" \
"vec3 tree_normal(TreeInstance t, vec3 n) {\n" \
"    vec3 w = t.axisX.xyz * (n.x / dot(t.axisX.xyz, t.axisX.xyz)) + t.axisY.xyz * (n.y / dot(t.axisY.xyz, t.axisY.xyz))\n" \
"           + t.axisZ.xyz * (n.z / dot(t.axisZ.xyz, t.axisZ.xyz));\n" \
"    return normalize(w);\n" \
"}\n" \
"// the sun's light left after its path through the canopy ellipsoid (texel space; optical depth in canopy radii)\n" \
"float tree_transmittance(TreeInstance t, vec3 p, vec3 sunWorld) {\n" \
"    vec3 r = vec3(t.canopy.z, t.canopy.y, t.canopy.z);\n" \
"    vec3 l = vec3(dot(sunWorld, t.axisX.xyz) / dot(t.axisX.xyz, t.axisX.xyz), dot(sunWorld, t.axisY.xyz) / dot(t.axisY.xyz, t.axisY.xyz),\n" \
"                  dot(sunWorld, t.axisZ.xyz) / dot(t.axisZ.xyz, t.axisZ.xyz)) / r;\n" \
"    vec3 q = (p - vec3(0.0, t.canopy.x, 0.0)) / r;\n" \
"    float a = dot(l, l), b = dot(q, l), c = dot(q, q) - 1.0;\n" \
"    float disc = b * b - a * c;\n" \
"    if (disc <= 0.0 || a < 1e-12) return 1.0;\n" \
"    float exitT = (-b + sqrt(disc)) / a;\n" \
"    float depth = clamp(max(exitT, 0.0) * sqrt(a), 0.0, 2.0);\n" \
"    return exp(-1.0 * depth);\n" \
"}\n" \
"// a cluster's corner: its centre (world) moved across the plane facing `toward` by card * halfWidth (texel units -> world)\n" \
"vec3 tree_cluster_corner(TreeInstance t, vec3 centre, vec2 card, float halfWidth, vec3 toward) {\n" \
"    vec3 right = cross(vec3(0.0, 1.0, 0.0), toward);\n" \
"    right = dot(right, right) > 1e-8 ? normalize(right) : vec3(1.0, 0.0, 0.0);\n" \
"    vec3 up = cross(toward, right);\n" \
"    // across by the tree's horizontal texel size, up by its vertical one (the game's cards stretch their texels upright)\n" \
"    return centre + (right * (card.x * length(t.axisX.xyz)) + up * (card.y * length(t.axisY.xyz))) * halfWidth;\n" \
"}\n" \
"// a revolved shell's texel s: its row's middle plus the vertex's place across the view from `toward` (texel units)\n" \
"float tree_view_s(TreeInstance t, vec3 p, float rowMiddle, vec3 toward) {\n" \
"    vec3 right = cross(vec3(0.0, 1.0, 0.0), toward);\n" \
"    right = dot(right, right) > 1e-8 ? normalize(right) : vec3(1.0, 0.0, 0.0);\n" \
"    return rowMiddle + (p.x * dot(t.axisX.xyz, right) + p.z * dot(t.axisZ.xyz, right)) / length(t.axisX.xyz);\n" \
"}\n" \
"// a leafy tree's art card: its vertex (u across the card, height, depth along the card's normal) turned to the card's angle and\n" \
"// moved to its trunk point (normal.x: 0 the canonical game card at the base, 1 the second game card (secondCard: its trunk point\n" \
"// x, z and angle), between them a card between the two; plus normal.y to the angle), in the tree's texel space\n" \
"vec3 tree_art_card_local(TreeInstance t, vec3 p, vec3 n) {\n" \
"    float a = n.x * t.secondCard.z + n.y;\n" \
"    vec2 d = vec2(cos(a), sin(a));\n" \
"    vec2 o = t.secondCard.xy * n.x;\n" \
"    return vec3(d.x * p.x - d.y * p.z + o.x, p.y, d.y * p.x + d.x * p.z + o.y);\n" \
"}\n" \
"vec4 tree_unpack(uint c) { return vec4(float(c & 255u), float((c >> 8) & 255u), float((c >> 16) & 255u), float(c >> 24)) / 255.0; }\n" \
"// a game card's vertex colours (RGBA8 corners: bottom left, bottom right, top left, top right in its s / t) at f in [0, 1]^2\n" \
"vec4 tree_card_colour(uvec4 c, vec2 f) {\n" \
"    vec4 b = mix(tree_unpack(c.x), tree_unpack(c.y), f.x);\n" \
"    vec4 t = mix(tree_unpack(c.z), tree_unpack(c.w), f.x);\n" \
"    return mix(b, t, f.y);\n" \
"}\n" \
"const float tree_depth_scale = 0.55;\n"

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
"#ifdef RHLE_TREE\n"   /* the volumetric forest (hle_forest.c): a tree mesh */
HLE_FOREST_BLOCK
"in vec2 v_card;\n"
"flat in vec3 v_info;     // kind, card seed, level dissolve\n"
"in vec3 v_local;\n"
"in vec3 v_localNormal;\n"
"flat in float v_viewProjected;\n"
HLE_TREE_KINDS
HLE_LOOK_HASH
"#endif\n"
"#if defined(RHLE_TREE_MODEL) || defined(RHLE_UNDERSTORY)\n"   /* the model trees (hle_forest_models.c), a wall's understory */
HLE_FOREST_BLOCK
HLE_LOOK_HASH
"#endif\n"
"#ifdef RHLE_TREE_MODEL\n"
HLE_TREE_MODEL_FS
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
"#ifdef RHLE_TREE_MODEL\n"
"    vec3 n = g_model_normal;   // the model tree's lit normal (its look normal target)\n"
"#else\n"
"    vec3 n = dot(v_wnrm, v_wnrm) > 1e-8 ? v_wnrm : cross(g_wpos_dx, g_wpos_dy);\n"
"#endif\n"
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
"#ifdef RHLE_TREE_MODEL\n"
"// A model tree's fragment (RHLEForestModels rhle_fs_tree_model / rhle_fs_tree_impostor): the texel recoloured, lit, the draw's\n"
"// fog, alpha path and blender (rhle_finish); the levels dissolved. Every derivative before the first discard.\n"
"void main() {\n"
"    g_dsx = dFdx(v_st_center); g_dsy = dFdy(v_st_center);\n"
"    g_zslope = max(abs(dFdx(FRAG_Z)), abs(dFdy(FRAG_Z)));\n"
"    g_wpos_dx = dFdx(v_wpos); g_wpos_dy = dFdy(v_wpos);\n"
"#ifdef RHLE_TREE_IMPOSTOR\n"
"    // between two views: a per-pixel dither by the angle (TAA blends it), no pop as the eye goes round\n"
"    float k = look_hash(uvec2(gl_FragCoord.xy) + 3u, uint(F.xform.w) + 5u) < v_views.z ? v_views.y : v_views.x;\n"
"    vec2 scale = vec2(0.25, 0.5);\n"
"    vec2 uv = (vec2(mod(k, 4.0), floor(k / 4.0)) + clamp(v_st, 0.002, 0.998)) * scale;\n"
"    vec2 dx = g_dsx * scale, dy = g_dsy * scale;   // the tile's own derivatives (no jump between tiles)\n"
"    vec4 texel = textureGrad(x0, uv, dx, dy);\n"
"    vec4 nm = textureGrad(x1, uv, dx, dy);\n"
"    vec3 nl = nm.xyz * 2.0 - 1.0;\n"
"    vec3 n = normalize(v_ax * nl.x + v_ay * nl.y + v_az * nl.z + 1e-5);\n"
"    float foliage = tree_model_foliage(nm.a, u_part.y, texel.rgb);\n"
"#else\n"
"    vec4 texel = textureGrad(x0, v_st, g_dsx, g_dsy);\n"
"    // multisampled (alpha to coverage): a hard cut, every sample or none (a soft ramp leaves thin leaves part covered, and TAA and\n"
"    // the motion blur then thin them to a mist); TAA smooths the edges\n"
"    if (u.lod.z != 0) texel.a = texel.a >= 0.5 ? 1.0 : 0.0;\n"
"    vec3 n = normalize(v_wnrm);\n"
"    if (!gl_FrontFacing) n = -n;\n"
"    float foliage = tree_model_foliage(u_part.x, u_part.z, texel.rgb);\n"
"#endif\n"
"    vec3 col = tree_model_lit(texel.rgb, n, foliage);\n"
"    vec4 cmb = vec4(col, texel.a);\n"
"    g_alpha_width = fwidth(cmb.a);\n"
"    g_model_normal = n;\n"
"    // the finer level keeps the pixels whose hash is under the fade, the coarser one (fade + 2) the rest\n"
"    float h = look_hash(uvec2(gl_FragCoord.xy), uint(F.xform.w));\n"
"    float fade = v_crownFade.y;\n"
"    if (fade < 1.5 ? h >= fade : h < fade - 2.0) discard;\n"
"    vec4 shade = v_shade;\n"
"    if (u.fogp.x > 0.5) shade.a = clamp((2.0 * FRAG_Z - 1.0) * u.fogp.y + u.fogp.z, 0.0, 255.0) / 255.0;\n"
"    if (u.lod.z == 0 && cmb.a < 0.5) discard;\n"
"    rhle_finish(cmb, shade, FRAG_Z);\n"
"}\n"
"#else\n"
"// Uber combiner: any key, selectors from uniforms.\n"
"void main() {\n"
"    g_dsx = dFdx(v_st_center); g_dsy = dFdy(v_st_center);\n"
"    g_zslope = max(abs(dFdx(FRAG_Z)), abs(dFdy(FRAG_Z)));\n"
"    g_wpos_dx = dFdx(v_wpos); g_wpos_dy = dFdy(v_wpos);\n"
"#ifdef RHLE_UNDERSTORY\n"
"    // a forest wall's strip under its model trees (RHLEForestShaders rhle_fs_wall_understory): kept below a ragged line well under\n"
"    // its canopy, spiky like the tops of the trees behind it (abs of sines: points up), darker toward the line\n"
"    vec2 utc = v_st * u.tile[0].xy - u.tile[0].zw + 0.5;\n"
"    float uline = F.strip.x + F.strip.y * (0.5 * sin(utc.x * 0.37 + 1.3) + 0.6 * abs(sin(utc.x * 1.9 + 0.4)) + 0.4 * abs(sin(utc.x * 4.3)) - 0.5);\n"
"    float um = uline - utc.y;\n"
"    float umWidth = fwidth(um);\n"
"#endif\n"
"#ifdef RHLE_TREE\n"
"    // a revolved shell of a leafy tree: the art projected flat along the two card normals it faces most (fixed in the world,\n"
"    // mirrored on the back), blended by its normal: from each card's own view the tree is the game's picture, between them a\n"
"    // solid blend (the st and their derivatives here, in uniform control flow)\n"
"    vec2 nxz = normalize(v_localNormal.xz + vec2(1e-5, 0.0));\n"
"    float wz = nxz.y * nxz.y, wx = nxz.x * nxz.x;\n"
"    vec2 texelZ = vec2(v_card.x + (nxz.y >= 0.0 ? v_local.x : -v_local.x), v_local.y) - 0.5;\n"
"    vec2 texelX = vec2(v_card.x + (nxz.x >= 0.0 ? -v_local.z : v_local.z), v_local.y) - 0.5;\n"
"    vec2 stZ = (texelZ + F.tile0.zw) / F.tile0.xy, stX = (texelX + F.tile0.zw) / F.tile0.xy;\n"
"    vec2 stZdx = dFdx(stZ), stZdy = dFdy(stZ), stXdx = dFdx(stX), stXdy = dFdy(stX);\n"
"#endif\n"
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
"#ifdef RHLE_TREE\n"
"    if (v_info.x > 5.5 && v_info.x < 7.5 && v_viewProjected < 0.5) {\n"
"        vec2 dsx = g_dsx, dsy = g_dsy;\n"
"        vec4 tz, tx, unused; float lz, lx;\n"
"        g_dsx = stZdx; g_dsy = stZdy;\n"
"        rhle_texels(stZ, tz, unused, lz, true, false);\n"
"        g_dsx = stXdx; g_dsy = stXdy;\n"
"        rhle_texels(stX, tx, unused, lx, true, false);\n"
"        g_dsx = dsx; g_dsy = dsy;\n"
"        t0 = (tz * wz + tx * wx) / max(wz + wx, 1e-4);\n"
"    }\n"
"#endif\n"
"    vec4 shade = v_shade;\n"
"    if (u.fogp.x > 0.5) shade.a = clamp((2.0 * FRAG_Z - 1.0) * u.fogp.y + u.fogp.z, 0.0, 255.0) / 255.0;\n"   /* per-pixel fog */
"#ifdef RHLE_UNDERSTORY\n"
"    shade.rgb *= mix(1.0, F.strip.z, smoothstep(uline * 0.45, uline, utc.y));\n"
"#endif\n"
"    vec4 cmb;\n"
"    if (cyc == 2) {\n"
"        cmb = t0;                                          // copy mode\n"
"    } else {\n"
"        cmb = combine(u.c0, u.a0, vec4(0.0), t0, t1, shade, lodfrac);\n"
"        if (cyc == 1) cmb = combine(u.c1, u.a1, cmb, t0, t1, shade, lodfrac);\n"
"    }\n"
"#ifdef RHLE_TREE\n"
"    // a shell seen edge on would be a streak of stretched texels: it thins away (the clusters round it face the eye)\n"
"    vec3 ng = cross(g_wpos_dx, g_wpos_dy);\n"
"    float facing = dot(ng, ng) > 1e-20 ? abs(dot(normalize(ng), normalize(v_wpos - F.eye.xyz))) : 1.0;\n"
"    float edgeOn = v_info.x > 1.5 && v_info.x < 3.5 ? 0.6 * (1.0 - smoothstep(0.08, 0.3, facing)) : 0.0;\n"
"    float mask = tree_mask(v_info.x, v_info.y, v_card) - edgeOn;\n"
"    cmb.a = min(cmb.a, clamp(0.5 + mask / max(fwidth(mask), 1e-4), 0.0, 1.0));\n"
"    if (v_info.x > 6.5 && v_info.x < 7.5) cmb.a = 1.0;   // the opaque core\n"
"#endif\n"
"#ifdef RHLE_UNDERSTORY\n"
"    cmb.a = min(cmb.a, clamp(0.5 + um / max(umWidth, 1e-4), 0.0, 1.0));\n"
"#endif\n"
"    g_alpha_width = fwidth(cmb.a);\n"
"#ifdef RHLE_TREE\n"
"    // the levels' dissolve: the finer level keeps the pixels whose hash is under the fade, the coarser one (fade + 2) the rest (a\n"
"    // cluster goes or comes whole, by its own seed: no speckle for TAA to smear; shells and trunks by a pixel hash); after every\n"
"    // derivative (uniform control flow)\n"
"    float fade = v_info.z;\n"
"    float h = tree_is_cluster(v_info.x) ? fract(v_info.y * 7.31 + 0.13) : look_hash(uvec2(gl_FragCoord.xy), uint(F.xform.w));\n"
"    if (fade < 1.5 ? h >= fade : h < fade - 2.0) discard;\n"
"    // an added art card seen obliquely would be a squeezed, streaky copy of the picture: it shows only while it faces the eye well,\n"
"    // dissolving between (the game's own cards stay, as in the game); and its sides (the art runs into the texture's edges: a\n"
"    // straight cut) are frayed away, a ragged inset per texel row\n"
"    if (tree_is_art_card(v_info.x) && v_info.y >= 9.5) {\n"
"        if (facing < 0.5 + 0.2 * look_hash(uvec2(gl_FragCoord.xy) + 7u, uint(F.xform.w))) discard;\n"
"        float row = floor(v_card.y * 64.0);\n"
"        float inset = 0.14 + 0.12 * fract(sin(row * 12.9898 + floor(v_info.y) * 3.7) * 43758.5453);\n"
"        if (min(v_card.x, 1.0 - v_card.x) < inset) discard;\n"
"    }\n"
"#endif\n"
"    rhle_finish(rhle_reflect(cmb, v_st), shade, FRAG_Z);\n"
"}\n"
"#endif\n";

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
    GLuint fi = glGetUniformBlockIndex(p, "ForestU");   /* the volumetric forest's programs */
    if (fi != GL_INVALID_INDEX) glUniformBlockBinding(p, fi, 1);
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

/* ---- the volumetric forest (hle_forest.c; RHLEForestShaders.swift) ----
 * rhle_vs_tree: a tree mesh's vertex per instance. A revolved shell (kinds 6, 7) of a pine is a little shallower along the view and
 * takes its texel s from its place across the view (the game's picture as the eye sees it); a leafy tree's art is projected in the
 * fragment program along the cards' normals. Lit by the sun with the canopy volume's normal (sky / ground ambient darkened inside the
 * canopy, the sun wrapped round the volume and through it, a little back-light at thin edges; half of it on a revolved shell, whose
 * texture's own shading leads), coloured with the game's vertex colours from the ground to the top. Cluster kinds (1, 4, 5) face
 * the eye (1/60 s earlier: the eye then). Its fragments are the draw-list fragment program with RHLE_TREE (the draw's own combiner,
 * fog and cut-out, the masks, the opaque core, the levels of detail dissolved). */
static const char *hle_vs_tree_src =
"#ifdef RUSH_DEPTH_CLAMP_IN_SHADER\n"
"out float v_zprime;\n"
"#endif\n"
HLE_FOREST_BLOCK
HLE_TREE_VERTEX
HLE_TREE_KINDS
HLE_LOOK_VIEW
"centroid out vec2 v_st;\n"
"centroid out vec4 v_shade;\n"
"out vec2 v_st_center;\n"
"centroid out vec3 v_wpos;\n"
"centroid out vec3 v_wnrm;\n"
"out vec2 v_card;\n"
"flat out vec3 v_info;     // kind, card seed, level dissolve\n"
"out vec3 v_local;         // a revolved shell: its place and normal in the tree's texel space (the projected art)\n"
"out vec3 v_localNormal;\n"
"flat out float v_viewProjected;   // 1: the art projected along the view (pines), 0: along the cards' normals (leafy trees)\n"
"void main() {\n"
"    TreeInstance t = TreeInstance(i_base, i_axisX, i_axisY, i_axisZ, i_colourBottom, i_colourTop, i_canopy, i_cornersA, i_cornersB, i_secondCard);\n"
"    vec3 p = a_pos;\n"
"    vec4 extra = a_extra;\n"
"    vec3 localNormal = a_normal;\n"
"    if (tree_is_art_card(extra.y)) {\n"
"        p = tree_art_card_local(t, p, a_normal);\n"
"        // the canopy sphere's normal (the cards light as one soft volume)\n"
"        vec3 q = vec3(p.x / t.canopy.z, (p.y - t.canopy.x) / t.canopy.y, p.z / t.canopy.z);\n"
"        localNormal = dot(q, q) > 1e-6 ? normalize(q) : vec3(0.0, 1.0, 0.0);\n"
"    }\n"
"    vec3 centre = tree_world(t, p);\n"
"    vec3 w = centre, wPrev = centre;\n"
"    if (extra.y > 5.5 && extra.y < 7.5 && t.axisY.w > 0.5) {\n"
"        // a revolved pine is a little shallower along the view than across it: up close its near side does not swell past the\n"
"        // game's picture (perspective), and it keeps its depth for occlusion, parallax and light\n"
"        vec3 axisPoint = t.base.xyz + t.axisY.xyz * p.y;\n"
"        vec3 toward = F.eye.xyz - (t.base.xyz + t.axisY.xyz * t.canopy.x);\n"
"        toward.y = 0.0;\n"
"        toward = dot(toward, toward) > 1e-6 ? normalize(toward) : vec3(0.0, 0.0, 1.0);\n"
"        vec3 offset = centre - axisPoint;\n"
"        w = axisPoint + offset - toward * (dot(offset, toward) * (1.0 - tree_depth_scale));\n"
"        vec3 towardPrev = F.prevEye.xyz - (t.base.xyz + t.axisY.xyz * t.canopy.x);\n"
"        towardPrev.y = 0.0;\n"
"        towardPrev = dot(towardPrev, towardPrev) > 1e-6 ? normalize(towardPrev) : toward;\n"
"        wPrev = axisPoint + offset - towardPrev * (dot(offset, towardPrev) * (1.0 - tree_depth_scale));\n"
"    }\n"
"    if (tree_is_cluster(extra.y)) {   // it faces the eye: 1/60 s earlier it faced the eye then\n"
"        w = tree_cluster_corner(t, centre, a_card, extra.w, normalize(F.eye.xyz - centre));\n"
"        wPrev = tree_cluster_corner(t, centre, a_card, extra.w, normalize(F.prevEye.xyz - centre));\n"
"    }\n"
"    vec4 c = F.clip * vec4(w, 1.0);\n"
"    c.x = c.x * F.xform.x + F.xform.y * c.w;\n"
"#ifdef RHLE_LOOK\n"
"    c = look_view(c);\n"
"    v_lookCur = c;\n"
"    if (F.xform.z > 0.5) {\n"
"        vec4 q = F.prevClip * vec4(wPrev, 1.0);\n"
"        q.x = q.x * F.xform.x + F.xform.y * q.w;\n"
"        v_lookPrev = look_view(q);\n"
"    } else {\n"
"        v_lookPrev = c;\n"
"    }\n"
"#endif\n"
"    if (tree_is_art_card(extra.y) && extra.z > 9.5) {\n"
"        // an added card is depth-tested as though a canopy radius farther from the eye: it shows through the game cards' gaps and\n"
"        // round them, never over their foliage (its place, and so its parallax, is its own)\n"
"        vec3 away = normalize(w - F.eye.xyz) * (t.canopy.z * length(t.axisX.xyz));\n"
"        vec4 back = F.clip * vec4(w + away, 1.0);\n"
"        back.x = back.x * F.xform.x + F.xform.y * back.w;\n"
"#ifdef RHLE_LOOK\n"
"        back = look_view(back);\n"
"#endif\n"
"        c.z = back.w > 1e-6 ? min(back.z / back.w, 1.0) * c.w : c.z;\n"
"    }\n"
"#ifdef RHLE_LOOK\n"
"    c.xy += u_viewJitter.xy * c.w;\n"
"#endif\n"
"#ifdef RUSH_DEPTH_CLAMP_IN_SHADER\n"
"    v_zprime = c.z;\n"
"    c.z = 0.0;\n"
"#else\n"
"    c.z = 2.0 * c.z - c.w;\n"              /* Metal 0..w clip z -> GL -w..w */
"#endif\n"
"    gl_Position = c;\n"
"    vec2 texel = a_texel - 0.5;                       // texel space -> the tile's coordinate (texel centres at whole numbers)\n"
"    if (extra.y > 5.5 && extra.y < 7.5 && t.axisY.w > 0.5) {   // a pine: the card's picture as the eye sees it, one view direction\n"
"        vec3 centreAxis = t.base.xyz + t.axisY.xyz * t.canopy.x;\n"
"        texel.x = tree_view_s(t, p, a_card.x, normalize(F.eye.xyz - centreAxis)) + a_card.y - 0.5;\n"
"    } else if (extra.y > 5.5 && extra.y < 7.5) {\n"
"        texel.x = a_card.x + a_card.y + p.x - 0.5;   // a leafy tree: the fragment projects the art (fixed in the world)\n"
"    }\n"
"    v_st = (texel + F.tile0.zw) / F.tile0.xy;\n"
"    v_st_center = v_st;\n"
"    v_wpos = w;\n"
"    vec3 n = tree_normal(t, localNormal);\n"
"    v_wnrm = n;\n"
"    vec3 L = F.sun.xyz;\n"
"    float diffuse = clamp((dot(n, L) + F.sunTint.w) / (1.0 + F.sunTint.w), 0.0, 1.0);\n"
"    float through = tree_transmittance(t, p, L);\n"
"    vec3 ambient = mix(F.ground.rgb, F.sky.rgb, n.y * 0.5 + 0.5) * (1.0 - F.sky.w * extra.x);\n"
"    vec3 toEye = normalize(w - F.eye.xyz);\n"
"    float back = pow(clamp(dot(toEye, L), 0.0, 1.0), 4.0) * F.ground.w * (1.0 - extra.x) * through;\n"
"    // about 1 on average (the game's colours are the tree's mean light): the sun lifts the lit side and lowers the far side\n"
"    vec3 light = ambient + F.sunTint.rgb * (F.sun.w * (diffuse * through - 0.3) + back);\n"
"    if (extra.y > 5.5 && extra.y < 6.5) light = 1.0 + (light - 1.0) * 0.5;   // a revolved tree: its texture's own shading leads\n"
"    // a leafy tree's cards: the game card's brightness, a gentle sun round the volume, the inner cards a little darker (untinted:\n"
"    // the art's own colours; the sun only lifts and lowers it a little round the volume)\n"
"    if (tree_is_art_card(extra.y)) light = vec3((1.0 + (dot(light, vec3(0.3, 0.59, 0.11)) - 1.0) * 0.3) * (1.0 - 0.5 * extra.x));\n"
"    vec4 col = mix(t.colourBottom, t.colourTop, clamp(p.y / max(t.canopy.w, 1.0), 0.0, 1.0));\n"
"    if (tree_is_art_card(extra.y)) {   // the game cards' own vertex colours across the card (a card between them: both)\n"
"        vec2 f = clamp(a_card, 0.0, 1.0);\n"
"        vec4 ca = tree_card_colour(t.cornersA, f), cb = tree_card_colour(t.cornersB, f);\n"
"        col = vec4(mix(ca, cb, clamp(a_normal.x, 0.0, 1.0)).rgb, col.a);\n"
"    }\n"
"    v_shade = vec4(col.rgb * light, col.a);\n"
"    v_card = a_card;\n"
"    v_info = vec3(extra.y, extra.z + t.base.w, t.axisX.w);\n"
"    v_local = vec3(p.x + a_card.y, p.y, p.z);   // the inner shells' slide moves their art\n"
"    v_localNormal = localNormal;\n"
"    v_viewProjected = t.axisY.w;\n"
"}\n";

/* rhle_vs_tree_shadow / rhle_fs_tree_shadow: the trees in the look's shadow map, clusters facing the sun, alpha-tested (texels and
 * cut-outs); of a level dissolve only the finer level casts. */
static const char *hle_vs_tree_shadow_src =
HLE_FOREST_BLOCK
HLE_TREE_VERTEX
HLE_TREE_KINDS
"uniform mat4 u_light;\n"
"out vec2 v_st;\n"
"out vec2 v_card;\n"
"flat out vec2 v_info;\n"
"void main() {\n"
"    TreeInstance t = TreeInstance(i_base, i_axisX, i_axisY, i_axisZ, i_colourBottom, i_colourTop, i_canopy, i_cornersA, i_cornersB, i_secondCard);\n"
"    vec3 p = a_pos;\n"
"    if (tree_is_art_card(a_extra.y)) p = tree_art_card_local(t, p, a_normal);\n"
"    vec3 w = tree_world(t, p);\n"
"    if (tree_is_cluster(a_extra.y)) w = tree_cluster_corner(t, w, a_card, a_extra.w, F.sun.xyz);\n"
"    vec4 lp = u_light * vec4(w, 1.0);\n"
"    lp.z = 2.0 * lp.z - lp.w;\n"
"    gl_Position = t.axisX.w > 1.5 ? vec4(0.0, 0.0, -2.0, 1.0) : lp;   // the coarser level of a dissolve: the finer one casts\n"
"    vec2 texel = a_texel - 0.5;\n"
"    if (a_extra.y > 5.5 && a_extra.y < 7.5) texel.x = (t.axisY.w > 0.5 ? tree_view_s(t, a_pos, a_card.x, F.sun.xyz)   // as the sun sees it\n"
"                                                   : a_card.x + a_pos.x) + a_card.y - 0.5;\n"
"    v_st = (texel + F.tile0.zw) / F.tile0.xy;\n"
"    v_card = a_card;\n"
"    v_info = vec2(a_extra.y, a_extra.z + t.base.w);\n"
"}\n";
static const char *hle_fs_tree_shadow_src =
HLE_DRAWU_BLOCK
HLE_TREE_KINDS
"uniform sampler2D x0;\n"
"in vec2 v_st;\n"
"in vec2 v_card;\n"
"flat in vec2 v_info;\n"
"out vec4 o_color;\n"
"void main() {\n"
"    if (tree_mask(v_info.x, v_info.y, v_card) < 0.0) discard;\n"
"    if ((v_info.x < 6.5 || v_info.x > 7.5) && u.tsize[0].w > 0.5) {   // (the core: opaque)\n"
"        vec2 tc = v_st * u.tile[0].xy - u.tile[0].zw;\n"
"        if (u.tsize[0].z > 0.5) tc += 0.5;\n"
"        if (texture(x0, tc / u.tsize[0].xy).a < 0.5) discard;\n"
"    }\n"
"    o_color = vec4(0.0);\n"
"}\n";

/* a program from vs / fs with `defines` before both */
static GLuint defined_program(const char *what, const char *defines, const char *vs, const char *fs)
{
    size_t n = strlen(defines);
    char *v = malloc(n + strlen(vs) + 1), *f = malloc(n + strlen(fs) + 1);
    GLuint p = 0;
    if (v && f) {
        strcpy(v, defines); strcat(v, vs);
        strcpy(f, defines); strcat(f, fs);
        p = program_with(what, v, f);
    }
    free(v); free(f);
    return p;
}
GLuint hle_shaders_tree_program(int look)
{
    return look ? defined_program("hle look tree", "#define RHLE_LOOK\n#define RHLE_TREE\n", hle_vs_tree_src, hle_fs_src)
                : defined_program("hle tree", "#define RHLE_TREE\n", hle_vs_tree_src, hle_fs_src);
}
GLuint hle_shaders_tree_shadow_program(void) { return program_with("hle look tree shadow", hle_vs_tree_shadow_src, hle_fs_tree_shadow_src); }

/* ---- the model trees (hle_forest_models.c; RHLEForestModels.swift, the same constants) ----
 * rhle_vs_tree_model: a model level's vertex per instance (attributes 0-2 the GLB vertex, 3-10 the instance); with RHLE_TREE_IMPOSTOR
 * rhle_vs_tree_impostor: a quad per instance from gl_VertexID facing the eye about the tree's axis, the two nearest of 8 views. The
 * fragments are the draw-list fragment program with RHLE_TREE_MODEL (and RHLE_TREE_IMPOSTOR). */
static const char *hle_vs_tree_model_src =
"#ifdef RUSH_DEPTH_CLAMP_IN_SHADER\n"
"out float v_zprime;\n"
"#endif\n"
HLE_FOREST_BLOCK
HLE_LOOK_VIEW
"layout(location = 3) in vec4 i_base;          // the trunk's foot (world), a seed\n"
"layout(location = 4) in vec4 i_axisX;         // the model's x in the world (scaled), w: the level fade\n"
"layout(location = 5) in vec4 i_axisY;         // its y (up; the tree's height), w: the crown's bottom (model units)\n"
"layout(location = 6) in vec4 i_axisZ;         // its z, w: the model's radius (model units)\n"
"layout(location = 7) in vec4 i_foliage;       // the foliage's palette colour, w: the model's mean foliage brightness\n"
"layout(location = 8) in vec4 i_bark;          // the bark's\n"
"layout(location = 9) in vec4 i_colourBottom;  // the game's vertex colours\n"
"layout(location = 10) in vec4 i_colourTop;\n"
"uniform vec4 u_part;\n"
"centroid out vec2 v_st;\n"
"centroid out vec4 v_shade;\n"
"out vec2 v_st_center;\n"
"centroid out vec3 v_wpos;\n"
"centroid out vec3 v_wnrm;\n"
"flat out vec3 v_crown;\n"
"flat out vec4 v_target;\n"
"flat out vec4 v_targetBark;\n"
"flat out vec2 v_crownFade;\n"
"flat out vec4 v_views;\n"
"flat out vec3 v_ax, v_ay, v_az;\n"
"vec3 tree_model_world(vec3 p) { return i_base.xyz + i_axisX.xyz * p.x + i_axisY.xyz * p.y + i_axisZ.xyz * p.z; }\n"
"vec3 tree_model_normal(vec3 n) {\n"
"    return normalize(i_axisX.xyz * (n.x / dot(i_axisX.xyz, i_axisX.xyz)) + i_axisY.xyz * (n.y / dot(i_axisY.xyz, i_axisY.xyz))\n"
"                     + i_axisZ.xyz * (n.z / dot(i_axisZ.xyz, i_axisZ.xyz)));\n"
"}\n"
"// the parts every model tree vertex shares: clip position and motion (static: the camera's alone), colour, crown, gains\n"
"void tree_model_common(vec3 w, vec3 wPrev, float height) {\n"
"    vec4 c = F.clip * vec4(w, 1.0);\n"
"    c.x = c.x * F.xform.x + F.xform.y * c.w;\n"
"#ifdef RHLE_LOOK\n"
"    c = look_view(c);\n"
"    v_lookCur = c;\n"
"    if (F.xform.z > 0.5) {\n"
"        vec4 q = F.prevClip * vec4(wPrev, 1.0);\n"
"        q.x = q.x * F.xform.x + F.xform.y * q.w;\n"
"        v_lookPrev = look_view(q);\n"
"    } else {\n"
"        v_lookPrev = c;\n"
"    }\n"
"    c.xy += u_viewJitter.xy * c.w;\n"
"#endif\n"
"#ifdef RUSH_DEPTH_CLAMP_IN_SHADER\n"
"    v_zprime = c.z;\n"
"    c.z = 0.0;\n"
"#else\n"
"    c.z = 2.0 * c.z - c.w;\n"
"#endif\n"
"    gl_Position = c;\n"
"    v_wpos = w;\n"
"    v_shade = mix(i_colourBottom, i_colourTop, clamp(height, 0.0, 1.0));\n"
"    v_crown = tree_model_world(vec3(0.0, (i_axisY.w + 1.0) * 0.5, 0.0));\n"
"    v_target = i_foliage;\n"
"    v_targetBark = i_bark;\n"
"    v_crownFade = vec2(max(i_axisZ.w * length(i_axisX.xyz), max((1.0 - i_axisY.w) * 0.5 * length(i_axisY.xyz), 1e-3)), i_axisX.w);\n"
"    v_views = vec4(0.0);\n"
"    v_ax = normalize(i_axisX.xyz); v_ay = normalize(i_axisY.xyz); v_az = normalize(i_axisZ.xyz);\n"
"}\n"
"#ifdef RHLE_TREE_IMPOSTOR\n"
"// An impostor: a quad standing on the trunk's foot, facing the eye about the tree's axis, size x size model units from bottom up\n"
"// (u_part.zw); the eye's direction picks the two nearest of the 8 baked views (view k seen from (sin a, 0, cos a) in the model's\n"
"// frame, a = k * 45 degrees).\n"
"const vec2 tree_quad[6] = vec2[6](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0));\n"
"vec3 tree_impostor_point(vec3 toward, vec2 q) {\n"
"    vec3 ay = normalize(i_axisY.xyz);\n"
"    vec3 e = toward - ay * dot(toward, ay);\n"
"    e = dot(e, e) > 1e-8 ? normalize(e) : normalize(i_axisZ.xyz);\n"
"    return i_base.xyz + cross(ay, e) * ((q.x - 0.5) * u_part.z * length(i_axisX.xyz)) + i_axisY.xyz * (u_part.w + q.y * u_part.z);\n"
"}\n"
"float tree_angle(vec2 v) { return v.x == 0.0 && v.y == 0.0 ? 0.0 : atan(v.y, v.x); }   // Metal's atan2(0, 0) = 0\n"
"void main() {\n"
"    vec2 q = tree_quad[gl_VertexID];\n"
"    vec3 toward = F.eye.xyz - i_base.xyz;\n"
"    vec3 w = tree_impostor_point(toward, q);\n"
"    vec3 wPrev = tree_impostor_point(F.prevEye.xyz - i_base.xyz, q);   // as it faced the eye 1/60 s earlier\n"
"    tree_model_common(w, wPrev, u_part.w + q.y * u_part.z);\n"
"    float f = fract(tree_angle(vec2(dot(toward, normalize(i_axisZ.xyz)), dot(toward, normalize(i_axisX.xyz)))) / 6.2831853 + 1.0) * 8.0;\n"
"    float k0 = floor(f);\n"
"    v_views = vec4(k0, mod(k0 + 1.0, 8.0), f - k0, 0.0);\n"
"    v_st = vec2(q.x, 1.0 - q.y);\n"
"    v_st_center = v_st;\n"
"    vec3 e = toward - v_ay * dot(toward, v_ay);\n"
"    v_wnrm = dot(e, e) > 1e-8 ? normalize(e) : v_az;\n"
"}\n"
"#else\n"
"layout(location = 0) in vec3 a_pos;\n"
"layout(location = 1) in vec3 a_normal;\n"
"layout(location = 2) in vec2 a_uv;\n"
"void main() {\n"
"    vec3 w = tree_model_world(a_pos);\n"
"    tree_model_common(w, w, a_pos.y);\n"
"    v_st = a_uv;\n"
"    v_st_center = a_uv;\n"
"    v_wnrm = tree_model_normal(a_normal);\n"
"}\n"
"#endif\n";

/* rhle_vs_tree_model_shadow / rhle_fs_tree_model_shadow: a mesh level from the sun, alpha-tested; the coarser level of a dissolve
 * does not cast */
static const char *hle_vs_tree_model_shadow_src =
"layout(location = 0) in vec3 a_pos;\n"
"layout(location = 2) in vec2 a_uv;\n"
"layout(location = 3) in vec4 i_base;\n"
"layout(location = 4) in vec4 i_axisX;\n"
"layout(location = 5) in vec4 i_axisY;\n"
"layout(location = 6) in vec4 i_axisZ;\n"
"uniform mat4 u_light;\n"
"out vec2 v_st;\n"
"void main() {\n"
"    vec4 p = u_light * vec4(i_base.xyz + i_axisX.xyz * a_pos.x + i_axisY.xyz * a_pos.y + i_axisZ.xyz * a_pos.z, 1.0);\n"
"    p.z = 2.0 * p.z - p.w;\n"
"    gl_Position = i_axisX.w > 1.5 ? vec4(0.0, 0.0, -2.0, 1.0) : p;\n"
"    v_st = a_uv;\n"
"}\n";
static const char *hle_fs_tree_model_shadow_src =
"uniform sampler2D x0;\n"
"in vec2 v_st;\n"
"out vec4 o_color;\n"
"void main() {\n"
"    if (texture(x0, v_st).a < 0.5) discard;\n"
"    o_color = vec4(0.0);\n"
"}\n";

GLuint hle_shaders_tree_model_program(int impostor, int look)
{
    static const char *names[2][2] = { { "hle tree model", "hle look tree model" }, { "hle tree impostor", "hle look tree impostor" } };
    static const char *defines[2][2] = {
        { "#define RHLE_TREE_MODEL\n", "#define RHLE_LOOK\n#define RHLE_TREE_MODEL\n" },
        { "#define RHLE_TREE_MODEL\n#define RHLE_TREE_IMPOSTOR\n", "#define RHLE_LOOK\n#define RHLE_TREE_MODEL\n#define RHLE_TREE_IMPOSTOR\n" } };
    return defined_program(names[impostor][look], defines[impostor][look], hle_vs_tree_model_src, hle_fs_src);
}
GLuint hle_shaders_tree_model_shadow_program(void)
{
    return program_with("hle look tree model shadow", hle_vs_tree_model_shadow_src, hle_fs_tree_model_shadow_src);
}
/* a forest wall's strip cut down to the understory (RHLEForestShaders rhle_fs_wall_understory): the draw-list vertex program */
GLuint hle_shaders_understory_program(int look)
{
    return look ? defined_program("hle look understory", "#define RHLE_LOOK\n#define RHLE_UNDERSTORY\n", hle_vs_src, hle_fs_src)
                : defined_program("hle understory", "#define RHLE_UNDERSTORY\n", hle_vs_src, hle_fs_src);
}
