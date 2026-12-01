// RenderHLE — the volumetric forest's shaders (RHLEForest; high quality, view only). Part of the renderer's library
// (RHLEShaders.librarySource, after the look's shaders: it uses the draw list's structs, the uber combiner and look_hash).
//   rhle_vs_tree / rhle_fs_tree                 a tree mesh per instance: lit by the sun with the canopy volume's normal, its
//                                               texels and the draw's own combiner, fog and alpha cut-out, cards masked into
//                                               leaf clusters and needle sprays, the levels of detail dissolved by a dither
//   rhle_vs_tree_shadow / rhle_fs_tree_shadow   the trees in the look's shadow map
//   rhle_fs_wall_understory                     a forest wall's strip, cut down below a ragged line and darker toward it
// The GL / WebGL 2 port is in Rush2049-Win/src/hle_forest.c, with the same constants.

extension RHLEForest {
    static let shaderSource = """
    // ---- forest ----
    struct RHLETreeVertex { packed_float3 pos; packed_float3 normal; packed_float2 texel; packed_float2 card; packed_float4 extra; };
    struct RHLETreeInstance { float4 base, axisX, axisY, axisZ, colourBottom, colourTop, canopy; uint4 cornersA, cornersB; float4 secondCard; };
    struct RHLEForestU {
        float4x4 clip;        // world -> framebuffer clip
        float4x4 prevClip;    // world now -> framebuffer clip 1/60 s earlier
        float4 xform;         // widescreen x scale, x shift, prevClip valid, frame number
        float4 sun;           // toward the sun (world), strength
        float4 sunTint;       // rgb, diffuse wrap
        float4 sky;           // ambient from above, occlusion darkening
        float4 ground;        // ambient from below, back-light translucency
        float4 tile0;         // the draw's tile 0: shift factors, uls / ult
        float4 eye;           // the camera (world)
        float4 strip;         // a wall's understory: cut line t, ragged amplitude, darkening
        float4 prevEye;       // the camera 1/60 s earlier
    };
    struct RHLETreeOut {
        float4 pos [[position]];
        float2 st [[centroid_perspective]];
        float4 shade [[centroid_perspective]];
        float2 stCenter;
        float3 wpos [[centroid_perspective]];
        float3 wnrm [[centroid_perspective]];
        float4 lookCur;
        float4 lookPrev;
        float2 card;
        float3 info [[flat]];   // kind, card seed, level fade
        float3 local;           // a revolved shell: its place and normal in the tree's texel space (the projected art)
        float3 localNormal;
        float viewProjected [[flat]];   // 1: the art projected along the view (pines), 0: along the cards' normals (leafy trees)
    };

    static float3 tree_world(RHLETreeInstance t, float3 p) { return t.base.xyz + t.axisX.xyz * p.x + t.axisY.xyz * p.y + t.axisZ.xyz * p.z; }
    // a direction from the tree's texel space to the world (normals: the axes are orthogonal, scaled)
    static float3 tree_normal(RHLETreeInstance t, float3 n) {
        float3 w = t.axisX.xyz * (n.x / dot(t.axisX.xyz, t.axisX.xyz)) + t.axisY.xyz * (n.y / dot(t.axisY.xyz, t.axisY.xyz))
                 + t.axisZ.xyz * (n.z / dot(t.axisZ.xyz, t.axisZ.xyz));
        return normalize(w);
    }
    // the sun's light left after its path through the canopy ellipsoid (texel space; optical depth in canopy radii)
    static float tree_transmittance(RHLETreeInstance t, float3 p, float3 sunWorld) {
        float3 r = float3(t.canopy.z, t.canopy.y, t.canopy.z);
        float3 l = float3(dot(sunWorld, t.axisX.xyz) / dot(t.axisX.xyz, t.axisX.xyz), dot(sunWorld, t.axisY.xyz) / dot(t.axisY.xyz, t.axisY.xyz),
                          dot(sunWorld, t.axisZ.xyz) / dot(t.axisZ.xyz, t.axisZ.xyz)) / r;
        float3 q = (p - float3(0.0, t.canopy.x, 0.0)) / r;
        float a = dot(l, l), b = dot(q, l), c = dot(q, q) - 1.0;
        float disc = b * b - a * c;
        if (disc <= 0.0 || a < 1e-12) return 1.0;
        float exitT = (-b + sqrt(disc)) / a;
        float depth = clamp(max(exitT, 0.0) * sqrt(a), 0.0, 2.0);
        return exp(-1.0 * depth);
    }
    // the cut-out of a cluster or shell (signed: > 0 inside; card in [-1, 1] for a cluster): kind 1 a leaf cluster (round, lobed),
    // kind 4 a needle spray (wide, drooping, many points), kind 5 a pine's leader
    // (tall, narrow), kind 2 a cone tier's ragged lower edge (card.x around, card.y 0 at the
    // apex .. 1 at the rim), others whole
    static float tree_mask(float kind, float seed, float2 card) {
        float s = seed * 6.2831853;
        float a = atan2(card.y, card.x);
        float leaf = 0.80 + 0.11 * sin(a * 5.0 + s) + 0.07 * sin(a * 9.0 + s * 2.7) + 0.04 * sin(a * 17.0 + s * 5.1) - length(card);
        float2 c = float2(card.x, card.y + 0.18 * card.x * card.x);     // droops at its ends
        float b = atan2(c.y, c.x);
        float spray = 0.80 + 0.06 * sin(b * 5.0 + s) + 0.09 * abs(sin(b * 15.0 + s * 2.3)) + 0.07 * abs(sin(b * 31.0 + s * 4.1)) - 0.08
                    - length(c * float2(0.9, 2.1));
        float leader = 0.75 + 0.1 * sin(a * 9.0 + s) + 0.06 * sin(a * 15.0 + s * 1.9) - length(card * float2(1.8, 0.95));
        float u = card.x * 6.2831853;
        float rim = 0.72 + 0.10 * sin(u * 7.0 + s) + 0.08 * abs(sin(u * 23.0 + s * 3.0)) + 0.05 * abs(sin(u * 53.0 + s * 1.7)) - card.y;
        if (kind > 0.5 && kind < 1.5) return leaf;
        if (kind > 5.5) return 1.0;
        if (kind > 4.5) return leader;
        if (kind > 3.5) return spray;
        return kind > 1.5 && kind < 2.5 ? rim : 1.0;
    }
    // a cluster's corner: its centre (world) moved across the plane facing `toward` by card * halfWidth (texel units -> world)
    static float3 tree_cluster_corner(RHLETreeInstance t, float3 centre, float2 card, float halfWidth, float3 toward) {
        float3 right = cross(float3(0.0, 1.0, 0.0), toward);
        right = dot(right, right) > 1e-8 ? normalize(right) : float3(1.0, 0.0, 0.0);
        float3 up = cross(toward, right);
        // across by the tree's horizontal texel size, up by its vertical one (the game's cards stretch their texels upright)
        return centre + (right * (card.x * length(t.axisX.xyz)) + up * (card.y * length(t.axisY.xyz))) * halfWidth;
    }
    // a revolved shell's texel s: its row's middle plus the vertex's place across the view from `toward` (texel units)
    static float tree_view_s(RHLETreeInstance t, float3 p, float rowMiddle, float3 toward) {
        float3 right = cross(float3(0.0, 1.0, 0.0), toward);
        right = dot(right, right) > 1e-8 ? normalize(right) : float3(1.0, 0.0, 0.0);
        return rowMiddle + (p.x * dot(t.axisX.xyz, right) + p.z * dot(t.axisZ.xyz, right)) / length(t.axisX.xyz);
    }
    // a leafy tree's art card: its vertex (u across the card, height, depth along the card's normal) turned to the card's angle
    // and moved to its trunk point (normal.x: 0 the canonical game card at the base, 1 the second game card (secondCard: its
    // trunk point x, z and angle), between them a card between the two; plus normal.y to the angle), in the tree's texel space
    static float3 tree_art_card_local(RHLETreeInstance t, float3 p, float3 n) {
        float a = n.x * t.secondCard.z + n.y;
        float2 d = float2(cos(a), sin(a));
        float2 o = t.secondCard.xy * n.x;
        return float3(d.x * p.x - d.y * p.z + o.x, p.y, d.y * p.x + d.x * p.z + o.y);
    }
    static bool tree_is_art_card(float kind) { return kind > 7.5 && kind < 8.5; }
    // a game card's vertex colours (RGBA8 corners: bottom left, bottom right, top left, top right in its s / t) at f in [0, 1]^2
    static float4 tree_card_colour(uint4 c, float2 f) {
        float4 b = mix(unpack_unorm4x8_to_float(c.x), unpack_unorm4x8_to_float(c.y), f.x);
        float4 t = mix(unpack_unorm4x8_to_float(c.z), unpack_unorm4x8_to_float(c.w), f.x);
        return mix(b, t, f.y);
    }
    constant float tree_depth_scale = 0.55;
    static bool tree_is_cluster(float kind) { return (kind > 0.5 && kind < 1.5) || (kind > 3.5 && kind < 5.5); }

    vertex RHLETreeOut rhle_vs_tree(const device RHLETreeVertex *mesh [[buffer(0)]], constant RHLEForestU &F [[buffer(1)]],
                                    constant RHLEViewU &view [[buffer(2)]], const device RHLETreeInstance *trees [[buffer(4)]],
                                    uint vid [[vertex_id]], uint iid [[instance_id]]) {
        RHLETreeOut o;
        RHLETreeInstance t = trees[iid];
        RHLETreeVertex v = mesh[vid];
        float3 p = float3(v.pos);
        float4 extra = float4(v.extra);
        float3 localNormal = float3(v.normal);
        if (tree_is_art_card(extra.y)) {
            p = tree_art_card_local(t, p, float3(v.normal));
            // the canopy sphere's normal (the cards light as one soft volume)
            float3 q = float3(p.x / t.canopy.z, (p.y - t.canopy.x) / t.canopy.y, p.z / t.canopy.z);
            localNormal = dot(q, q) > 1e-6 ? normalize(q) : float3(0.0, 1.0, 0.0);
        }
        float3 centre = tree_world(t, p);
        float3 w = centre, wPrev = centre;
        if (extra.y > 5.5 && extra.y < 7.5 && t.axisY.w > 0.5) {
            // a revolved tree is a little shallower along the view than across it: up close its near side does not swell past the
            // game's picture (perspective), and it keeps its depth for occlusion, parallax and light
            float3 axisPoint = t.base.xyz + t.axisY.xyz * p.y;
            float3 toward = F.eye.xyz - (t.base.xyz + t.axisY.xyz * t.canopy.x);
            toward.y = 0.0;
            toward = dot(toward, toward) > 1e-6 ? normalize(toward) : float3(0.0, 0.0, 1.0);
            float3 offset = centre - axisPoint;
            w = axisPoint + offset - toward * (dot(offset, toward) * (1.0 - tree_depth_scale));
            float3 towardPrev = F.prevEye.xyz - (t.base.xyz + t.axisY.xyz * t.canopy.x);
            towardPrev.y = 0.0;
            towardPrev = dot(towardPrev, towardPrev) > 1e-6 ? normalize(towardPrev) : toward;
            wPrev = axisPoint + offset - towardPrev * (dot(offset, towardPrev) * (1.0 - tree_depth_scale));
        }
        if (tree_is_cluster(extra.y)) {   // it faces the eye: 1/60 s earlier it faced the eye then (its true motion for TAA and blur)
            w = tree_cluster_corner(t, centre, float2(v.card), extra.w, normalize(F.eye.xyz - centre));
            wPrev = tree_cluster_corner(t, centre, float2(v.card), extra.w, normalize(F.prevEye.xyz - centre));
        }
        float4 c = F.clip * float4(w, 1.0);
        c.x = c.x * F.xform.x + F.xform.y * c.w;
        c = rhle_view(c, view);
        o.lookCur = c;
        if (F.xform.z > 0.5) {
            float4 q = F.prevClip * float4(wPrev, 1.0);
            q.x = q.x * F.xform.x + F.xform.y * q.w;
            o.lookPrev = rhle_view(q, view);
        } else {
            o.lookPrev = c;
        }
        if (tree_is_art_card(extra.y) && extra.z > 9.5) {
            // an added card is depth-tested as though a canopy radius farther from the eye: it shows through the game cards' gaps
            // and round them, never over their foliage (its place, and so its parallax, is its own)
            float3 away = normalize(w - F.eye.xyz) * (t.canopy.z * length(t.axisX.xyz));
            float4 back = F.clip * float4(w + away, 1.0);
            back.x = back.x * F.xform.x + F.xform.y * back.w;
            back = rhle_view(back, view);
            c.z = back.w > 1e-6 ? min(back.z / back.w, 1.0) * c.w : c.z;
        }
        c.xy += view.jitter.xy * c.w;
        o.pos = c;
        float2 texel = float2(v.texel) - 0.5;              // texel space -> the tile's coordinate (texel centres at whole numbers)
        if (extra.y > 5.5 && extra.y < 7.5 && t.axisY.w > 0.5) {   // a pine: the card's picture as the eye sees it, one view direction for the whole tree
            float3 centreAxis = t.base.xyz + t.axisY.xyz * t.canopy.x;
            texel.x = tree_view_s(t, p, float2(v.card).x, normalize(F.eye.xyz - centreAxis)) + float2(v.card).y - 0.5;
        } else if (extra.y > 5.5 && extra.y < 7.5) {
            texel.x = float2(v.card).x + float2(v.card).y + p.x - 0.5;   // a leafy tree: the fragment projects the art (fixed in the world)
        }
        o.st = (texel + F.tile0.zw) / F.tile0.xy;
        o.stCenter = o.st;
        o.wpos = w;
        float3 n = tree_normal(t, localNormal);
        o.wnrm = n;
        // light: sky / ground ambient darkened inside the canopy, the sun wrapped round the volume and through it,
        float3 L = F.sun.xyz;
        float diffuse = saturate((dot(n, L) + F.sunTint.w) / (1.0 + F.sunTint.w));
        float through = tree_transmittance(t, p, L);
        float3 ambient = mix(F.ground.rgb, F.sky.rgb, n.y * 0.5 + 0.5) * (1.0 - F.sky.w * extra.x);
        float3 toEye = normalize(w - F.eye.xyz);
        float back = pow(saturate(dot(toEye, L)), 4.0) * F.ground.w * (1.0 - extra.x) * through;
        // about 1 on average (the game's colours are the tree's mean light): the sun lifts the lit side and lowers the far side
        float3 light = ambient + F.sunTint.rgb * (F.sun.w * (diffuse * through - 0.3) + back);
        if (extra.y > 5.5 && extra.y < 6.5) light = 1.0 + (light - 1.0) * 0.5;   // a revolved tree: its texture's own shading leads
        // a leafy tree's cards: the game card's brightness, a gentle sun round the volume, the inner cards a little darker
        // (untinted: the art's own colours; the sun only lifts and lowers it a little round the volume)
        if (tree_is_art_card(extra.y)) light = float3((1.0 + (dot(light, float3(0.3, 0.59, 0.11)) - 1.0) * 0.3) * (1.0 - 0.5 * extra.x));
        float4 col = mix(t.colourBottom, t.colourTop, saturate(p.y / max(t.canopy.w, 1.0)));
        if (tree_is_art_card(extra.y)) {   // the game cards' own vertex colours across the card (a card between them: both)
            float2 f = saturate(float2(v.card));
            float4 a = tree_card_colour(t.cornersA, f), b = tree_card_colour(t.cornersB, f);
            col = float4(mix(a, b, saturate(float3(v.normal).x)).rgb, col.a);
        }
        o.shade = float4(col.rgb * light, col.a);
        o.card = float2(v.card);
        o.info = float3(extra.y, extra.z + t.base.w, t.axisX.w);
        o.local = float3(p.x + float2(v.card).y, p.y, p.z);   // the inner shells' slide moves their art
        o.localNormal = localNormal;
        o.viewProjected = t.axisY.w;
        return o;
    }

    fragment FOut rhle_fs_tree(RHLETreeOut in [[stage_in]], constant RHLEDrawU &u [[buffer(0)]], constant RHLEForestU &F [[buffer(1)]],
                               RHLE_TEX_PARAMS) {
        // the levels' dissolve: the finer level keeps the pixels whose hash is under the fade, the coarser one (fade + 2) the rest
        float fade = in.info.z;
        // (a cluster goes or comes whole, by its own seed: no speckle for TAA to smear; shells and trunks by a pixel hash)
        float h = tree_is_cluster(in.info.x) ? fract(in.info.y * 7.31 + 0.13) : look_hash(uint2(in.pos.xy), uint(F.xform.w));
        if (fade < 1.5 ? h >= fade : h < fade - 2.0) discard_fragment();
        VOut v;
        v.pos = in.pos; v.st = in.st; v.shade = in.shade; v.stCenter = in.stCenter; v.wpos = in.wpos; v.wnrm = in.wnrm;
        v.lookCur = in.lookCur; v.lookPrev = in.lookPrev;
        float4 t0, t1; float lodfrac;
        rhle_texels(v, u, RHLE_TEX_PASS, t0, t1, lodfrac, true, true);
        // a revolved shell: the art projected flat along the two card normals it faces most (fixed in the world, mirrored on the
        // back), blended by its normal: from each card's own view the tree is the game's picture, between them a solid blend
        float2 nxz = normalize(in.localNormal.xz + float2(1e-5, 0.0));
        float wz = nxz.y * nxz.y, wx = nxz.x * nxz.x;
        VOut vz = v, vx = v;
        float2 texelZ = float2(in.card.x + (nxz.y >= 0.0 ? in.local.x : -in.local.x), in.local.y) - 0.5;
        float2 texelX = float2(in.card.x + (nxz.x >= 0.0 ? -in.local.z : in.local.z), in.local.y) - 0.5;
        vz.st = (texelZ + F.tile0.zw) / F.tile0.xy; vz.stCenter = vz.st;
        vx.st = (texelX + F.tile0.zw) / F.tile0.xy; vx.stCenter = vx.st;
        float4 tz, tx, unused; float lz, lx;
        rhle_texels(vz, u, RHLE_TEX_PASS, tz, unused, lz, true, false);
        rhle_texels(vx, u, RHLE_TEX_PASS, tx, unused, lx, true, false);
        if (in.info.x > 5.5 && in.info.x < 7.5 && in.viewProjected < 0.5) t0 = (tz * wz + tx * wx) / max(wz + wx, 1e-4);
        float4 shade = rhle_shade(v, u);
        float4 cmb = combine(u.c0, u.a0, float4(0.0), t0, t1, shade, u, lodfrac);
        if (u.mode.x == 1) cmb = combine(u.c1, u.a1, cmb, t0, t1, shade, u, lodfrac);
        // a shell seen edge on would be a streak of stretched texels: it thins away (the clusters round it face the eye)
        float3 ng = cross(dfdx(in.wpos), dfdy(in.wpos));
        float facing = dot(ng, ng) > 1e-20 ? abs(dot(normalize(ng), normalize(in.wpos - F.eye.xyz))) : 1.0;
        float edgeOn = in.info.x > 1.5 && in.info.x < 3.5 ? 0.6 * (1.0 - smoothstep(0.08, 0.3, facing)) : 0.0;
        float m = tree_mask(in.info.x, in.info.y, in.card) - edgeOn;
        cmb.a = min(cmb.a, saturate(0.5 + m / max(fwidth(m), 1e-4)));
        if (in.info.x > 6.5 && in.info.x < 7.5) cmb.a = 1.0;   // the opaque core
        // an added art card seen obliquely would be a squeezed, streaky copy of the picture: it shows only while it faces the eye
        // well, dissolving between (the game's own cards stay, as in the game)
        if (tree_is_art_card(in.info.x) && in.info.y >= 9.5 && facing < 0.5 + 0.2 * look_hash(uint2(in.pos.xy) + 7u, uint(F.xform.w))) discard_fragment();
        // and its sides (the art runs into the texture's edges: a straight cut) are frayed away, a ragged inset per texel row
        if (tree_is_art_card(in.info.x) && in.info.y >= 9.5) {
            float row = floor(in.card.y * 64.0);
            float inset = 0.14 + 0.12 * fract(sin(row * 12.9898 + floor(in.info.y) * 3.7) * 43758.5453);
            if (min(in.card.x, 1.0 - in.card.x) < inset) discard_fragment();
        }
        return rhle_finish(cmb, shade, v, u);
    }

    struct RHLETreeShadowOut { float4 pos [[position]]; float2 st; float2 card; float2 info [[flat]]; };
    vertex RHLETreeShadowOut rhle_vs_tree_shadow(const device RHLETreeVertex *mesh [[buffer(0)]], constant RHLEForestU &F [[buffer(1)]],
                                                 constant RHLEViewU &view [[buffer(2)]], const device RHLETreeInstance *trees [[buffer(4)]],
                                                 uint vid [[vertex_id]], uint iid [[instance_id]]) {
        RHLETreeShadowOut o;
        RHLETreeInstance t = trees[iid];
        RHLETreeVertex v = mesh[vid];
        float4 extra = float4(v.extra);
        float3 p = float3(v.pos);
        if (tree_is_art_card(extra.y)) p = tree_art_card_local(t, p, float3(v.normal));
        float3 w = tree_world(t, p);
        if (tree_is_cluster(extra.y)) w = tree_cluster_corner(t, w, float2(v.card), extra.w, F.sun.xyz);   // clusters face the sun
        o.pos = view.light * float4(w, 1.0);
        float2 texel = float2(v.texel) - 0.5;
        if (extra.y > 5.5 && extra.y < 7.5) texel.x = (t.axisY.w > 0.5 ? tree_view_s(t, float3(v.pos), float2(v.card).x, F.sun.xyz)   // as the sun sees it
                                                       : float2(v.card).x + float3(v.pos).x) + float2(v.card).y - 0.5;
        o.st = (texel + F.tile0.zw) / F.tile0.xy;
        o.card = float2(v.card);
        o.info = float2(extra.y, extra.z + t.base.w);
        if (t.axisX.w > 1.5) o.pos = float4(0.0, 0.0, -2.0, 1.0);   // the coarser level of a dissolve: the finer one casts
        return o;
    }
    fragment void rhle_fs_tree_shadow(RHLETreeShadowOut in [[stage_in]], constant RHLEDrawU &u [[buffer(0)]],
                                      texture2d<float> x0 [[texture(0)]], sampler s0 [[sampler(0)]]) {
        RHLEGrad g; g.dx = float2(0.0); g.dy = float2(0.0); g.use = false;
        if (tree_mask(in.info.x, in.info.y, in.card) < 0.0) discard_fragment();
        if ((in.info.x < 6.5 || in.info.x > 7.5) && u.tsize[0].w > 0.5 && sample_tile(x0, s0, in.st, u.tile[0], u.tsize[0], g).a < 0.5) discard_fragment();
    }

    // A forest wall's strip under its rows of trees: kept below a ragged line well under its canopy, darker toward the line (the
    // shade under the trees), its own combiner, fog and cut-out otherwise.
    fragment FOut rhle_fs_wall_understory(VOut in [[stage_in]], constant RHLEDrawU &u [[buffer(0)]], constant RHLEForestU &F [[buffer(1)]],
                                          RHLE_TEX_PARAMS) {
        float2 tc = in.st * u.tile[0].xy - u.tile[0].zw + 0.5;
        // spiky like the tops of the trees behind it (abs of sines: points up), never a smooth ridge
        float line = F.strip.x + F.strip.y * (0.5 * sin(tc.x * 0.37 + 1.3) + 0.6 * abs(sin(tc.x * 1.9 + 0.4)) + 0.4 * abs(sin(tc.x * 4.3)) - 0.5);
        float m = line - tc.y;
        float4 t0, t1; float lodfrac;
        rhle_texels(in, u, RHLE_TEX_PASS, t0, t1, lodfrac, true, true);
        float4 shade = rhle_shade(in, u);
        shade.rgb *= mix(1.0, F.strip.z, smoothstep(line * 0.45, line, tc.y));
        float4 cmb = combine(u.c0, u.a0, float4(0.0), t0, t1, shade, u, lodfrac);
        if (u.mode.x == 1) cmb = combine(u.c1, u.a1, cmb, t0, t1, shade, u, lodfrac);
        cmb.a = min(cmb.a, saturate(0.5 + m / max(fwidth(m), 1e-4)));
        return rhle_finish(cmb, shade, in, u);
    }

    """
}
