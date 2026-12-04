// render2/shaders/reflect_resolve.wgsl — the reflections over time (half resolution): this frame's traced texel (one GGX-scattered
// ray from one of its 2 x 2 pixels: noisy, and a highlight that one ray finds and the next misses sparkles) blended with last frame's
// result, reprojected by the motion vectors, clipped to this frame's neighbourhood (a 3 x 3 box, wider in luminance where the surface
// is rough: its reflection is a blur anyway) and weighted against fireflies (1 / (1 + luminance)); where the history is not this
// surface's (off screen, another depth) the frame's own texels, filtered by the roughness, start it again. Misses already hold the
// probes (reflect.wgsl).

@group(0) @binding(0) var<uniform> frame: Frame;
@group(0) @binding(1) var current: texture_2d<f32>;       // reflect.wgsl's output: radiance, hit confidence
@group(0) @binding(2) var history: texture_2d<f32>;       // last frame's resolve: radiance, view depth
@group(0) @binding(3) var motion: texture_2d<f32>;
@group(0) @binding(4) var depthTexture: texture_depth_2d;
@group(0) @binding(5) var specular: texture_2d<f32>;
@group(0) @binding(6) var linearClamp: sampler;
@group(0) @binding(7) var resolved: texture_storage_2d<rgba16float, write>;

struct ResolveParams { historyValid: f32, enabled: f32, pad1: f32, pad2: f32 };   // enabled 0: this frame's texel as it is (A/B)
@group(0) @binding(8) var<uniform> params: ResolveParams;

fn weight_of(c: vec3f) -> f32 { return 1.0 / (1.0 + luminance(c)); }

@compute @workgroup_size(8, 8)
fn cs_reflect_resolve(@builtin(global_invocation_id) id: vec3u) {
    let size = vec2i(textureDimensions(resolved));
    if (i32(id.x) >= size.x || i32(id.y) >= size.y) { return; }
    let p = vec2i(id.xy);
    let full = vec2i(textureDimensions(depthTexture));
    let fp = min(p * 2, full - 1);
    let d = textureLoad(depthTexture, fp, 0);
    if (d <= 0.0) { textureStore(resolved, p, vec4f(0.0)); return; }
    let depth = frame.eye.w / d;
    if (params.enabled < 0.5) { textureStore(resolved, p, vec4f(textureLoad(current, p, 0).rgb, depth)); return; }
    let roughness = textureLoad(specular, fp, 0).a;
    // the neighbourhood: firefly-weighted mean and the box (YCoCg-free: luminance-weighted rgb is enough at half resolution)
    let r = select(1, 2, roughness > 0.25);
    var sum = vec3f(0.0);
    var wsum = 0.0;
    var lo = vec3f(1e9);
    var hi = vec3f(-1e9);
    var m1 = vec3f(0.0);
    var m2 = vec3f(0.0);
    var n = 0.0;
    for (var y = -r; y <= r; y++) {
        for (var x = -r; x <= r; x++) {
            let q = clamp(p + vec2i(x, y), vec2i(0), size - 1);
            let c = textureLoad(current, q, 0).rgb;
            let qd = textureLoad(depthTexture, min(q * 2, full - 1), 0);
            if (qd <= 0.0) { continue; }
            // same surface: depth within a few percent
            let sameSurface = exp(-abs(frame.eye.w / qd - depth) / (0.03 * depth + 0.03));
            let w = weight_of(c) * sameSurface;
            sum += c * w;
            wsum += w;
            let cc = c / (1.0 + luminance(c));
            m1 += cc;
            m2 += cc * cc;
            n += 1.0;
        }
    }
    let spatial = sum / max(wsum, 1e-5);
    let mean = m1 / max(n, 1.0);
    let sigma = sqrt(max(m2 / max(n, 1.0) - mean * mean, vec3f(0.0)));
    let k = mix(1.0, 2.5, clamp(roughness * 2.0, 0.0, 1.0));
    lo = mean - sigma * k;
    hi = mean + sigma * k;
    // this frame's sample: a mirror keeps its own texel, a rough surface the filtered one
    let own = textureLoad(current, p, 0).rgb;
    let sample = mix(own, spatial, clamp(roughness * 4.0, 0.0, 1.0));
    var result = sample;
    let uv = (vec2f(fp) + 0.5) * frame.screen.zw;
    let mv = textureLoad(motion, fp, 0).xy;
    let prevUv = uv - mv;
    if (params.historyValid > 0.5 && all(prevUv >= vec2f(0.0)) && all(prevUv <= vec2f(1.0))) {
        let h = textureSampleLevel(history, linearClamp, prevUv, 0.0);
        // the history's depth (w) against this pixel's: another surface's reflection is not reused
        let depthOk = abs(h.w - depth) < 0.06 * depth + 0.1;
        if (depthOk) {
            let hc = h.rgb / (1.0 + luminance(h.rgb));
            let clipped = clamp(hc, lo, hi);
            let hr = clipped / max(1.0 - luminance(clipped), 1e-4);
            // history weight: high for rough (noisy, blurry anyway), lower for mirrors (sharp, they move with the view); less when moving fast
            let speed = length(mv * frame.screen.xy);
            let keep = mix(0.8, 0.94, clamp(roughness * 3.0, 0.0, 1.0)) * mix(1.0, 0.85, clamp(speed / 24.0, 0.0, 1.0));
            // firefly-weighted blend (Karis): a bright new sample does not flash
            let ws = (1.0 - keep) * weight_of(sample);
            let wh = keep * weight_of(hr);
            result = (sample * ws + hr * wh) / max(ws + wh, 1e-5);
        }
    }
    textureStore(resolved, p, vec4f(result, depth));
}
