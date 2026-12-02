// RenderHLE — the look's shaders (RHLELook; high quality, view only). Part of the renderer's library (RHLEShaders.librarySource):
// the shadow pass uses the draw list's structs; the post-processing kernels run on the scene pass's targets:
//   colour  rgba16Float: the 3D view as the game combines it (gamma-encoded), the game's additive light above 1 (RHLEDrawU.look.x)
//   normal  rgba8Unorm:  the surface normal, world space (n * 0.5 + 0.5)
//   motion  rgba16Float: the pixel's screen motion over 1/60 s (uv), the material (1 car, 2 world, 3 sky / backdrop, 0 nothing)
//   depth   depth32Float
// The GL / WebGL 2 port (Rush2049-Win/src/hle_look.c) runs the same steps as fragment passes, with the same constants.

extension RHLELook {
    static let shaderSource = """
    // ---- look: shadow pass (the cars from the sun, depth only) ----
    // The car and wheel draws are alpha-blended cut-outs (the wheels' round edge is the texture's alpha): a caster is its texture's
    // opaque texels, as in the scene.
    struct RHLEShadowOut { float4 pos [[position]]; float2 st; };
    vertex RHLEShadowOut rhle_vs_shadow(const device RHLEVertexIn *v [[buffer(0)]], constant RHLEViewU &view [[buffer(2)]],
                                        uint vid [[vertex_id]]) {
        RHLEShadowOut o;
        o.pos = view.light * float4(float3(v[vid].world), 1.0);
        o.st = float2(v[vid].st);
        return o;
    }
    vertex RHLEShadowOut rhle_vs_shadow_glb(const device RHLEGlbIn *v [[buffer(0)]], constant RHLEGlbU &g [[buffer(1)]],
                                            constant RHLEViewU &view [[buffer(2)]], uint vid [[vertex_id]]) {
        RHLEShadowOut o;
        o.pos = view.light * (g.mv * float4(float3(v[vid].pos), 1.0));
        o.st = float2(v[vid].uv);
        return o;
    }
    fragment void rhle_fs_shadow(RHLEShadowOut in [[stage_in]], constant RHLEDrawU &u [[buffer(0)]],
                                 texture2d<float> x0 [[texture(0)]], sampler s0 [[sampler(0)]]) {
        RHLEGrad g; g.dx = float2(0.0); g.dy = float2(0.0); g.use = false;
        if (u.tsize[0].w > 0.5 && sample_tile(x0, s0, in.st, u.tile[0], u.tsize[0], g).a < 0.5) discard_fragment();
    }
    // the tone-mapped image as the first thing in the HUD pass, with the scene's depth: a HUD draw that compares depth sees the 3D
    // view's, as without the look (the online version's name tags, game/render/name_tags.h)
    struct RHLELookImageOut { float4 color [[color(0)]]; float depth [[depth(any)]]; };
    fragment RHLELookImageOut rhle_fs_look_image(float4 pos [[position]], texture2d<float> img [[texture(0)]],
                                                 depth2d<float> sceneDepth [[texture(1)]]) {
        RHLELookImageOut o;
        o.color = float4(img.read(uint2(pos.xy)).rgb, 1.0);
        o.depth = sceneDepth.read(uint2(pos.xy));
        return o;
    }

    // ---- look: post-processing ----
    struct RHLELookU {
        float4x4 vp;          // world -> clip of this frame's view (placement and kick, no jitter)
        float4x4 invVp;       // (ndc x, ndc y, depth, 1) -> world (homogeneous)
        float4x4 lightVp;     // world -> the shadow map
        float4 size;          // W, H, 1 / W, 1 / H
        float4 sunDir;        // toward the sun (world)
        float4 sunScreen;     // uv, 1 = in front of the camera, how much of the glow is on screen
        float4 sunColor;      // linear rgb, sun glow strength
        float4 fogA;          // density, height falloff, -, max
        float4 fogColor;      // linear rgb
        float4 shadowP;       // strength, normal offset (world units), shadow map texel, -
        float4 shadowTint;
        float4 ssrP;          // strength, roughness, max distance (world units), wetness
        float4 hdrP;          // sky expand, -, surface expand, -
        float4 bloomP;        // threshold, knee, intensity
        float4 gradeP;        // exposure, contrast, saturation, sharpen
        float4 gradeShadow, gradeHigh;
        float4 taaP;          // feedback, refresh interval / (1/60 s), history valid
        float4 mbP;           // shutter (fraction of 1/60 s), most pixels
        int4 flags;           // RHLE_LOOK_* bits
        float4 misc;          // frame number, blur direction x, y
    };
    constant int RHLE_LOOK_SHADOWS = 1, RHLE_LOOK_SSR = 2, RHLE_LOOK_FOG = 4, RHLE_LOOK_TAA = 8, RHLE_LOOK_MOTION = 16, RHLE_LOOK_BLOOM = 32;

    static float3 look_linear(float3 c) { return pow(clamp(c, 0.0, 1.0), 2.2) + max(c - 1.0, 0.0); }
    static float3 look_gamma(float3 c) { return pow(max(c, 0.0), 1.0 / 2.2); }
    static float look_luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
    static float look_max3(float3 c) { return max(c.r, max(c.g, c.b)); }
    static float look_hash(uint2 p, uint s) {
        uint h = p.x * 1973u + p.y * 9277u + s * 26699u + 0x9E37u;
        h = (h ^ (h >> 13)) * 0x5bd1e995u; h ^= h >> 15; h *= 0x27d4eb2du; h ^= h >> 16;
        return float(h & 0xFFFFFFu) / 16777216.0;
    }
    static float2 look_uv(float4 c) { return float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5); }
    static bool look_onscreen(float2 uv) { return all(uv >= 0.0) && all(uv <= 1.0); }
    // The world position of a depth sample, and its clip w (the distance along the view axis).
    static float3 look_world(constant RHLELookU &u, float2 uv, float depth, thread float &clipW) {
        float4 h = u.invVp * float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
        clipW = 1.0 / h.w;
        return h.xyz / h.w;
    }
    static float look_clip_w(constant RHLELookU &u, float2 uv, float depth) {
        float4 r = float4(u.invVp[0].w, u.invVp[1].w, u.invVp[2].w, u.invVp[3].w);
        return 1.0 / dot(r, float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0));
    }
    // Wet asphalt: up-facing, unsaturated and not bright (road; not grass, paint lines or sand).
    static float look_wet(float3 n, float3 sceneGamma, constant RHLELookU &u) {
        float mx = look_max3(sceneGamma), mn = min(sceneGamma.r, min(sceneGamma.g, sceneGamma.b));
        float sat = (mx - mn) / max(mx, 1e-3);
        return smoothstep(0.82, 0.95, n.y) * (1.0 - smoothstep(0.16, 0.40, sat)) * (1.0 - smoothstep(0.72, 0.95, mx)) * u.ssrP.w;
    }

    // Wet road reflections, half resolution: marched in world space and projected per step, rays that leave the screen fall back
    // to the car reflections' environment cube. Out: the reflected colour (linear) and how much of it to use (a).
    kernel void look_ssr(texture2d<float> scene [[texture(0)]], depth2d<float> depth [[texture(1)]],
                         texture2d<float> normals [[texture(2)]], texture2d<float> motion [[texture(3)]],
                         texture2d<float, access::write> out [[texture(4)]], texturecube<float> envmap [[texture(5)]],
                         constant RHLELookU &u [[buffer(0)]], sampler ls [[sampler(0)]], uint2 id [[thread_position_in_grid]]) {
        if (id.x >= out.get_width() || id.y >= out.get_height()) return;
        uint2 fid = min(id * 2u, uint2(u.size.xy) - 1u);
        float mat = motion.read(fid).z;
        float d = depth.read(fid);
        if (mat < 1.5 || mat > 2.5 || d >= 1.0) { out.write(float4(0.0), id); return; }
        float3 n = normalize(normals.read(fid).xyz * 2.0 - 1.0);
        float wet = look_wet(n, scene.read(fid).rgb, u);
        if (wet < 0.01) { out.write(float4(0.0), id); return; }
        float2 uv = (float2(fid) + 0.5) * u.size.zw;
        float pw;
        float3 p = look_world(u, uv, d, pw);
        float3 v = normalize(p);
        uint fr = uint(u.misc.x);
        float h1 = look_hash(id, 11u + fr * 7u), h2 = look_hash(id, 13u + fr * 5u), h3 = look_hash(id, 17u + fr * 3u);
        float3 t = normalize(cross(n, abs(n.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0))), b = cross(n, t);
        float3 nr = normalize(n + u.ssrP.y * ((h1 * 2.0 - 1.0) * t + (h2 * 2.0 - 1.0) * b));
        float3 rd = reflect(v, nr);
        if (dot(rd, n) < 0.02) rd = normalize(rd + n * (0.02 - dot(rd, n)));
        float dist = length(p);
        float stepLen = max(dist * 0.03, 16.0);
        float3 o = p + n * 2.0;
        float tr = stepLen * (0.3 + h3);
        bool hit = false; float2 huv = float2(0.0);
        for (int i = 0; i < 32; i++) {
            float4 c = u.vp * float4(o + rd * tr, 1.0);
            if (c.w <= 1.0) break;
            float2 q = look_uv(c);
            if (!look_onscreen(q)) break;
            float qd = depth.sample(ls, q);
            if (qd < 1.0) {
                float gap = c.w - look_clip_w(u, q, qd);
                if (gap > 0.0 && gap < max(stepLen * 2.5, tr * 0.08)) { hit = true; huv = q; break; }
            }
            tr += stepLen; stepLen *= 1.1;
            if (tr > u.ssrP.z) break;
        }
        float4 e = envmap.sample(ls, rd, level(2.0));
        float3 col = mix(u.fogColor.rgb, look_linear(e.rgb / max(e.a, 1e-3)), smoothstep(0.0, 0.6, e.a));
        if (hit) {
            float fade = smoothstep(0.0, 0.08, min(huv.x, 1.0 - huv.x)) * smoothstep(0.0, 0.08, min(huv.y, 1.0 - huv.y));
            col = mix(col, look_linear(scene.sample(ls, huv).rgb), fade);
        }
        out.write(float4(min(col, 16.0), wet), id);
    }

    // Linear HDR from the scene: the bright sky and bright texels expanded above 1, the sun's glow, the car shadows, the wet road's
    // reflections and a little height fog.
    kernel void look_light(texture2d<float> scene [[texture(0)]], depth2d<float> depth [[texture(1)]],
                           texture2d<float> normals [[texture(2)]], texture2d<float> motion [[texture(3)]],
                           depth2d<float> shadow [[texture(4)]], texture2d<float> refl [[texture(5)]],
                           texture2d<float, access::write> out [[texture(6)]], constant RHLELookU &u [[buffer(0)]],
                           sampler ls [[sampler(0)]], sampler ss [[sampler(1)]], uint2 id [[thread_position_in_grid]]) {
        if (id.x >= uint(u.size.x) || id.y >= uint(u.size.y)) return;
        int fl = u.flags.x;
        float4 sc = scene.read(id);
        float3 c = look_linear(sc.rgb);
        float mat = motion.read(id).z;
        float d = depth.read(id);
        bool geo = mat > 0.5 && mat < 2.5 && d < 1.0;
        float2 uv = (float2(id) + 0.5) * u.size.zw;
        // highlights above 1: the sky (and a little of the bright texels on geometry: neon, lamps)
        float m = look_max3(min(sc.rgb, 1.0));
        float k = smoothstep(0.6, 1.0, m);
        c *= 1.0 + (geo ? u.hdrP.z : u.hdrP.x) * k * k;
        if (!geo && u.sunColor.w > 0.0 && u.sunScreen.z > 0.5) {
            float2 asp = float2(u.size.x * u.size.w, 1.0);
            float d2 = dot((uv - u.sunScreen.xy) * asp, (uv - u.sunScreen.xy) * asp);
            c += u.sunColor.rgb * u.sunColor.w * (2.0 * exp(-d2 * 9000.0) + 0.35 * exp(-d2 * 300.0) + 0.08 * exp(-d2 * 25.0));
        }
        if (geo) {
            float pw;
            float3 p = look_world(u, uv, d, pw);
            float3 n = normalize(normals.read(id).xyz * 2.0 - 1.0);
            bool car = mat < 1.5;
            if ((fl & RHLE_LOOK_SHADOWS) && !car) {
                float ndl = dot(n, u.sunDir.xyz);
                float4 lp = u.lightVp * float4(p + n * u.shadowP.y, 1.0);
                float2 suv = float2(lp.x * 0.5 + 0.5, 0.5 - lp.y * 0.5);
                if (look_onscreen(suv) && lp.z < 1.0 && lp.z > 0.0) {
                    float lit = 0.0;
                    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++)
                        lit += shadow.sample_compare(ss, suv + float2(dx, dy) * u.shadowP.z, lp.z);
                    lit /= 9.0;
                    float edge = smoothstep(0.0, 0.1, min(min(suv.x, 1.0 - suv.x), min(suv.y, 1.0 - suv.y)));
                    float occl = (1.0 - lit) * smoothstep(0.0, 0.06, ndl) * edge;
                    c *= mix(float3(1.0), u.shadowTint.rgb * (1.0 - u.shadowP.x), occl);
                }
            }
            if ((fl & RHLE_LOOK_SSR) && !car) {
                float4 r = refl.sample(ls, uv);
                float wet = look_wet(n, sc.rgb, u);
                if (wet > 0.01) {
                    float3 v = normalize(p);
                    float f = min(0.04 + 0.96 * pow(1.0 - saturate(-dot(n, v)), 5.0), 0.65);
                    float amount = f * wet * u.ssrP.x * saturate(r.a / max(wet, 1e-3));
                    c *= 1.0 - 0.2 * wet;
                    c = mix(c, r.rgb, amount);
                }
            }
            if (fl & RHLE_LOOK_FOG) {
                float dist = length(p);
                float3 v = p / max(dist, 1e-3);
                float b = u.fogA.y;
                float dy = v.y * dist * b;
                float g = abs(dy) > 1e-3 ? (1.0 - exp(-dy)) / dy : 1.0;
                float amount = min(1.0 - exp(-u.fogA.x * dist * g), u.fogA.w);
                float sunAmt = pow(saturate(dot(v, u.sunDir.xyz)), 6.0);
                c = mix(c, mix(u.fogColor.rgb, u.sunColor.rgb, sunAmt * 0.4), amount);
            }
        }
        out.write(float4(c, 1.0), id);
    }

    // Half-resolution reflections: a 5-tap blur along one axis (misc.yz), depth-blind (the road is one surface).
    kernel void look_blur(texture2d<float> src [[texture(0)]], texture2d<float, access::write> out [[texture(1)]],
                          constant RHLELookU &u [[buffer(0)]], uint2 id [[thread_position_in_grid]]) {
        if (id.x >= src.get_width() || id.y >= src.get_height()) return;
        const float w[3] = {0.4, 0.2, 0.1};
        int2 dir = int2(int(u.misc.y), int(u.misc.z));
        int2 lim = int2(src.get_width(), src.get_height()) - 1;
        float4 s = src.read(id) * w[0];
        for (int k = 1; k < 3; k++) {
            s += src.read(uint2(clamp(int2(id) + dir * k * 2, int2(0), lim))) * w[k];
            s += src.read(uint2(clamp(int2(id) - dir * k * 2, int2(0), lim))) * w[k];
        }
        out.write(s, id);
    }

    static float3 look_ycocg(float3 c) { return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b); }
    static float3 look_rgb(float3 y) { return float3(y.x + y.y - y.z, y.x + y.z, y.x - y.y - y.z); }
    static float3 look_tonemap_weight(float3 c) { return c / (1.0 + look_luma(c)); }
    static float3 look_tonemap_unweight(float3 c) { return c / max(1.0 - look_luma(c), 1e-3); }
    static float3 look_catmull_rom(texture2d<float> t, sampler s, float2 uv, float2 size) {
        float2 pos = uv * size, c = floor(pos - 0.5) + 0.5, f = pos - c;
        float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
        float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
        float2 w12 = w1 + w2, t12 = (c + w2 / w12) / size, t0 = (c - 1.0) / size, t3 = (c + 2.0) / size;
        float3 r = t.sample(s, float2(t12.x, t0.y)).rgb * (w12.x * w0.y)
                 + t.sample(s, float2(t0.x, t12.y)).rgb * (w0.x * w12.y) + t.sample(s, t12).rgb * (w12.x * w12.y)
                 + t.sample(s, float2(t3.x, t12.y)).rgb * (w3.x * w12.y) + t.sample(s, float2(t12.x, t3.y)).rgb * (w12.x * w3.y);
        float wsum = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
        return max(r / wsum, 0.0);
    }
    // The motion of a pixel for reprojection: that of the nearest surface in its 3 x 3 neighbourhood (edges follow the object
    // in front), over 1/60 s.
    static float2 look_motion_nearest(texture2d<float> motion, depth2d<float> depth, uint2 id, constant RHLELookU &u) {
        int2 lim = int2(u.size.xy) - 1;
        float best = 2.0; int2 at = int2(id);
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
            int2 q = clamp(int2(id) + int2(dx, dy), int2(0), lim);
            float d = depth.read(uint2(q));
            if (d < best) { best = d; at = q; }
        }
        return motion.read(uint2(at)).xy;
    }

    // TAA: this frame (jittered) blended into the reprojected history, the history clipped to this frame's neighbourhood (YCoCg
    // variance clipping).
    kernel void look_taa(texture2d<float> cur [[texture(0)]], texture2d<float> hist [[texture(1)]],
                         texture2d<float> motion [[texture(2)]], depth2d<float> depth [[texture(3)]],
                         texture2d<float, access::write> out [[texture(4)]], constant RHLELookU &u [[buffer(0)]],
                         sampler ls [[sampler(0)]], uint2 id [[thread_position_in_grid]]) {
        if (id.x >= uint(u.size.x) || id.y >= uint(u.size.y)) return;
        float3 c = cur.read(id).rgb;
        if (u.taaP.z < 0.5) { out.write(float4(c, 1.0), id); return; }
        float3 m1 = float3(0.0), m2 = float3(0.0);
        int2 lim = int2(u.size.xy) - 1;
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
            float3 s = look_ycocg(look_tonemap_weight(cur.read(uint2(clamp(int2(id) + int2(dx, dy), int2(0), lim))).rgb));
            m1 += s; m2 += s * s;
        }
        m1 /= 9.0; m2 /= 9.0;
        float3 sigma = sqrt(max(m2 - m1 * m1, 0.0));
        float2 uv = (float2(id) + 0.5) * u.size.zw;
        float2 mv = look_motion_nearest(motion, depth, id, u) * u.taaP.y;
        float2 prev = uv - mv;
        if (!look_onscreen(prev)) { out.write(float4(c, 1.0), id); return; }
        float3 h = look_ycocg(look_tonemap_weight(look_catmull_rom(hist, ls, prev, u.size.xy)));
        float3 lo = m1 - 1.1 * sigma, hi = m1 + 1.1 * sigma;
        float3 centre = 0.5 * (hi + lo), ext = 0.5 * (hi - lo) + 1e-4;
        float3 off = h - centre;
        float3 ts = abs(off / ext);
        float mx = max(ts.x, max(ts.y, ts.z));
        if (mx > 1.0) h = centre + off / mx;
        // fast motion keeps less history (less smear)
        float feedback = mix(u.taaP.x, 0.75, saturate(length(mv * u.size.xy) / 40.0));
        float3 res = look_tonemap_unweight(mix(look_tonemap_weight(c), look_rgb(h), feedback));
        out.write(float4(res, 1.0), id);
    }

    // Motion blur along each pixel's motion (the camera's and each object's, from the game's interpolation), 12 taps; background
    // taps leave out pixels of a car that moves less than the centre (a car the camera follows stays sharp).
    kernel void look_motion_blur(texture2d<float> src [[texture(0)]], texture2d<float> motion [[texture(1)]],
                                 texture2d<float, access::write> out [[texture(2)]], constant RHLELookU &u [[buffer(0)]],
                                 sampler ls [[sampler(0)]], uint2 id [[thread_position_in_grid]]) {
        if (id.x >= uint(u.size.x) || id.y >= uint(u.size.y)) return;
        float2 uv = (float2(id) + 0.5) * u.size.zw;
        float4 mc = motion.read(id);
        float3 c = src.read(id).rgb;
        float2 vel = mc.xy * u.size.xy * u.mbP.x;
        float len = length(vel);
        if (len > u.mbP.y) { vel *= u.mbP.y / len; len = u.mbP.y; }
        if (len < 0.75) { out.write(float4(c, 1.0), id); return; }
        bool centreCar = mc.z > 0.5 && mc.z < 1.5;
        float j = look_hash(id, uint(u.misc.x) + 31u);
        float3 acc = float3(0.0); float ws = 0.0;
        const int N = 12;
        int2 lim = int2(u.size.xy) - 1;
        for (int i = 0; i < N; i++) {
            float t = (float(i) + j) / float(N) - 0.5;
            float2 s = uv + vel * t * u.size.zw;
            float4 ms = motion.read(uint2(clamp(int2(s * u.size.xy), int2(0), lim)));
            bool sampleCar = ms.z > 0.5 && ms.z < 1.5;
            float w = (sampleCar && !centreCar && length(ms.xy * u.size.xy * u.mbP.x) < len * 0.5) ? 0.0 : 1.0;
            acc += src.sample(ls, s).rgb * w; ws += w;
        }
        out.write(float4(ws > 0.0 ? acc / ws : c, 1.0), id);
    }

    kernel void look_bloom_prefilter(texture2d<float> src [[texture(0)]], texture2d<float, access::write> out [[texture(1)]],
                                     constant RHLELookU &u [[buffer(0)]], sampler ls [[sampler(0)]], uint2 id [[thread_position_in_grid]]) {
        if (id.x >= out.get_width() || id.y >= out.get_height()) return;
        float2 uv = (float2(id) + 0.5) / float2(out.get_width(), out.get_height());
        float2 tx = 1.0 / float2(src.get_width(), src.get_height());
        float3 c = (src.sample(ls, uv + float2(-tx.x, -tx.y)).rgb + src.sample(ls, uv + float2(tx.x, -tx.y)).rgb
                  + src.sample(ls, uv + float2(-tx.x, tx.y)).rgb + src.sample(ls, uv + float2(tx.x, tx.y)).rgb) * 0.25;
        c = min(c, 40.0);
        float br = look_max3(c), T = u.bloomP.x, K = T * u.bloomP.y;
        float rq = clamp(br - T + K, 0.0, 2.0 * K);
        rq = rq * rq / (4.0 * K + 1e-4);
        out.write(float4(c * (max(rq, br - T) / max(br, 1e-4)), 1.0), id);
    }
    kernel void look_bloom_down(texture2d<float> src [[texture(0)]], texture2d<float, access::write> out [[texture(1)]],
                                constant RHLELookU &u [[buffer(0)]], sampler ls [[sampler(0)]], uint2 id [[thread_position_in_grid]]) {
        if (id.x >= out.get_width() || id.y >= out.get_height()) return;
        float2 uv = (float2(id) + 0.5) / float2(out.get_width(), out.get_height());
        float2 tx = 1.0 / float2(src.get_width(), src.get_height());
        float3 a = src.sample(ls, uv).rgb * 0.5;
        float3 b = (src.sample(ls, uv + float2(-tx.x, -tx.y)).rgb + src.sample(ls, uv + float2(tx.x, -tx.y)).rgb
                  + src.sample(ls, uv + float2(-tx.x, tx.y)).rgb + src.sample(ls, uv + float2(tx.x, tx.y)).rgb) * 0.125;
        out.write(float4(a + b, 1.0), id);
    }
    // up: out = this level + a tent of the level below (`lower` already holds the levels below it)
    kernel void look_bloom_up(texture2d<float> lower [[texture(0)]], texture2d<float> level [[texture(1)]],
                              texture2d<float, access::write> out [[texture(2)]], constant RHLELookU &u [[buffer(0)]],
                              sampler ls [[sampler(0)]], uint2 id [[thread_position_in_grid]]) {
        if (id.x >= out.get_width() || id.y >= out.get_height()) return;
        float2 uv = (float2(id) + 0.5) / float2(out.get_width(), out.get_height());
        float2 tx = 1.0 / float2(lower.get_width(), lower.get_height());
        float3 s = lower.sample(ls, uv).rgb * 4.0;
        s += (lower.sample(ls, uv + float2(tx.x, 0)).rgb + lower.sample(ls, uv - float2(tx.x, 0)).rgb
            + lower.sample(ls, uv + float2(0, tx.y)).rgb + lower.sample(ls, uv - float2(0, tx.y)).rgb) * 2.0;
        s += lower.sample(ls, uv + tx).rgb + lower.sample(ls, uv - tx).rgb
           + lower.sample(ls, uv + float2(tx.x, -tx.y)).rgb + lower.sample(ls, uv + float2(-tx.x, tx.y)).rgb;
        out.write(float4(level.read(id).rgb + s / 16.0, 1.0), id);
    }

    // Tone map and grade: TAA's softening given back (a light sharpen), bloom, exposure, a mild contrast, a filmic shoulder that is
    // the identity below 0.62 (mid-tones keep the game's values), saturation, a split tint (warm highlights, cool shadows), gamma.
    kernel void look_tonemap(texture2d<float> hdr [[texture(0)]], texture2d<float> bloom [[texture(1)]],
                             texture2d<float, access::write> out [[texture(2)]], texture2d<float> motion [[texture(3)]],
                             constant RHLELookU &u [[buffer(0)]], sampler ls [[sampler(0)]], uint2 id [[thread_position_in_grid]]) {
        if (id.x >= uint(u.size.x) || id.y >= uint(u.size.y)) return;
        if (u.flags.y == 1) {   // RUSH_LOOK_DEBUG=motion: the motion over 1/60 s in pixels / 16 (red x, green y), the material in blue
            float4 m = motion.read(id);
            out.write(float4(abs(m.xy * u.size.xy) / 16.0, m.z / 3.0, 1.0), id);
            return;
        }
        float3 c = hdr.read(id).rgb;
        if (u.gradeP.w > 0.0) {
            int2 lim = int2(u.size.xy) - 1;
            float3 nb = hdr.read(uint2(clamp(int2(id) + int2(1, 0), int2(0), lim))).rgb + hdr.read(uint2(clamp(int2(id) - int2(1, 0), int2(0), lim))).rgb
                      + hdr.read(uint2(clamp(int2(id) + int2(0, 1), int2(0), lim))).rgb + hdr.read(uint2(clamp(int2(id) - int2(0, 1), int2(0), lim))).rgb;
            c = max(c + (c - nb * 0.25) * u.gradeP.w, 0.0);
        }
        float2 uv = (float2(id) + 0.5) * u.size.zw;
        if (u.flags.x & RHLE_LOOK_BLOOM) c += bloom.sample(ls, uv).rgb * u.bloomP.z;
        c *= u.gradeP.x;
        c = 0.18 * pow(max(c, 0.0) / 0.18, u.gradeP.y);
        float m = look_max3(c), k = 0.62;
        if (m > k) { float s = k + (1.0 - k) * (1.0 - exp(-(m - k) / (1.0 - k))); c *= s / m; }
        float l = look_luma(c);
        c = max(mix(float3(l), c, u.gradeP.z), 0.0);
        float wsh = 1.0 - smoothstep(0.0, 0.3, l), whi = smoothstep(0.3, 0.9, l);
        c *= mix(float3(1.0), u.gradeShadow.rgb, wsh) * mix(float3(1.0), u.gradeHigh.rgb, whi);
        out.write(float4(look_gamma(saturate(c)), 1.0), id);
    }

    """
}
