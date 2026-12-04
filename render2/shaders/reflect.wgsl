// render2/shaders/reflect.wgsl — the environment's specular radiance per pixel: screen-space reflections (a ray marched against the
// depth buffer from a GGX-sampled direction: rough surfaces scatter their rays, TAA resolves the noise), falling back to the
// prefiltered reflection probes (then the sky) where the ray leaves the screen or the surface is too rough to march

@group(0) @binding(0) var<uniform> frame: Frame;
@group(0) @binding(1) var depthTexture: texture_depth_2d;
@group(0) @binding(2) var normals: texture_2d<f32>;
@group(0) @binding(3) var sceneColor: texture_2d<f32>;
@group(0) @binding(4) var specular: texture_2d<f32>;
@group(0) @binding(5) var probes: texture_cube_array<f32>;
@group(0) @binding(6) var sky: texture_2d<f32>;
@group(0) @binding(7) var linearClamp: sampler;
@group(0) @binding(8) var reflectionOut: texture_storage_2d<rgba16float, write>;

struct ReflectParams { maxRoughness: f32, maxDistance: f32, thickness: f32, steps: f32 };
@group(0) @binding(9) var<uniform> params: ReflectParams;

fn view_depth(d: f32) -> f32 { return frame.eye.w / max(d, 1e-7); }

fn view_position(uv: vec2f, d: f32) -> vec3f {
    let depth = view_depth(d);
    let ndc = vec2f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return vec3f((ndc.x + frame.proj[2][0]) * depth / frame.proj[0][0], (ndc.y + frame.proj[2][1]) * depth / frame.proj[1][1], -depth);
}

fn project(p: vec3f) -> vec2f {
    let c = frame.proj * vec4f(p, 1.0);
    return vec2f(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);
}

fn probe_radiance(p: vec3f, r: vec3f, roughness: f32) -> vec3f {
    let count = u32(frame.probeInfo.x);
    let levels = f32(textureNumLevels(probes));
    let lod = sqrt(roughness) * (levels - 1.0);
    var sum = vec3f(0.0);
    var weight = 0.0;
    for (var i = 0u; i < count; i++) {
        let pr = frame.probes[i];
        let w = clamp(1.0 - distance(p, pr.xyz) / pr.w, 0.0, 1.0);
        if (w <= 0.0) { continue; }
        let ww = w * w + 1e-4;
        sum += textureSampleLevel(probes, linearClamp, r, i, lod).rgb * ww;
        weight += ww;
    }
    if (weight <= 0.0) {
        return textureSampleLevel(sky, linearClamp, equirect_uv(r), roughness * 6.0).rgb * frame.skyAmbient.w;
    }
    return sum / weight;
}

// a GGX half vector around n (tangent frame built here), for the sample xi
fn sample_ggx(n: vec3f, a: f32, xi: vec2f) -> vec3f {
    let phi = 2.0 * PI * xi.x;
    let cosT = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
    let sinT = sqrt(max(1.0 - cosT * cosT, 0.0));
    let up = select(vec3f(1.0, 0.0, 0.0), vec3f(0.0, 0.0, 1.0), abs(n.z) < 0.999);
    let t = normalize(cross(up, n));
    let b = cross(n, t);
    return normalize(t * (sinT * cos(phi)) + b * (sinT * sin(phi)) + n * cosT);
}

@compute @workgroup_size(8, 8)
fn cs_reflect(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(reflectionOut);
    if (id.x >= size.x || id.y >= size.y) { return; }
    // half resolution: each texel traces from one of its 2 x 2 full-resolution pixels, a different one each frame (TAA averages them)
    let out = vec2i(id.xy);
    let phase = u32(frame.settings2.y);
    let fullSize = vec2i(textureDimensions(depthTexture));
    let pixel = min(out * 2 + vec2i(i32(phase & 1u), i32((phase >> 1u) & 1u)), fullSize - 1);
    let d = textureLoad(depthTexture, pixel, 0);
    let spec = textureLoad(specular, pixel, 0);
    if (d <= 0.0 || max(spec.r, max(spec.g, spec.b)) < 1e-4) { textureStore(reflectionOut, out, vec4f(0.0)); return; }
    let roughness = spec.a;
    let uv = (vec2f(pixel) + 0.5) * frame.screen.zw;
    let p = view_position(uv, d);
    let nWorld = textureLoad(normals, pixel, 0).xyz;
    let n = normalize((frame.view * vec4f(nWorld, 0.0)).xyz);
    let v = normalize(-p);
    let a = max(roughness * roughness, 0.001);
    let xi = vec2f(ign(vec2f(pixel), frame.settings2.y), ign(vec2f(pixel) + vec2f(37.0, 11.0), frame.settings2.y * 1.618));
    var h = n;
    if (roughness > 0.02) { h = sample_ggx(n, a, xi * vec2f(1.0, 0.85)); }
    var r = reflect(-v, h);
    if (dot(r, n) <= 0.0) { r = reflect(-v, n); }
    let worldP = (frame.invView * vec4f(p, 1.0)).xyz;
    let worldR = normalize((frame.invView * vec4f(r, 0.0)).xyz);
    let fallback = probe_radiance(worldP, worldR, roughness);

    var hitColor = vec3f(0.0);
    var confidence = 0.0;
    if (roughness <= params.maxRoughness) {
        // the ray's end: maxDistance on, or where it would cross the near plane
        var len = params.maxDistance;
        if (r.z > 0.0) { len = min(len, (-p.z - frame.eye.w * 1.5) / r.z); }
        let e = p + r * len;
        let s0 = uv;
        let s1 = project(e);
        let iz0 = 1.0 / p.z;
        let iz1 = 1.0 / e.z;
        let steps = params.steps;
        let jitter = ign(vec2f(pixel) + vec2f(5.0, 3.0), frame.settings2.y);
        var prevT = 0.0;
        var hitT = -1.0;
        for (var i = 1.0; i <= steps; i += 1.0) {
            let t = (i - 1.0 + jitter) / steps;
            let suv = mix(s0, s1, t);
            if (any(suv < vec2f(0.0)) || any(suv > vec2f(1.0))) { break; }
            let rayDepth = -1.0 / mix(iz0, iz1, t);
            let sceneDepth = view_depth(textureLoad(depthTexture, vec2i(suv * frame.screen.xy), 0));
            let diff = rayDepth - sceneDepth;
            if (diff > 0.0 && diff < params.thickness + 0.02 * rayDepth) { hitT = t; break; }
            prevT = t;
        }
        if (hitT > 0.0) {
            // refine between the last miss and the hit
            var t0 = prevT;
            var t1 = hitT;
            for (var k = 0; k < 5; k++) {
                let tm = (t0 + t1) * 0.5;
                let suv = mix(s0, s1, tm);
                let rayDepth = -1.0 / mix(iz0, iz1, tm);
                let sceneDepth = view_depth(textureLoad(depthTexture, vec2i(suv * frame.screen.xy), 0));
                if (rayDepth > sceneDepth) { t1 = tm; } else { t0 = tm; }
            }
            let huv = mix(s0, s1, t1);
            let edge = min(min(huv.x, 1.0 - huv.x), min(huv.y, 1.0 - huv.y));
            let hitDepth = textureLoad(depthTexture, vec2i(huv * frame.screen.xy), 0);
            confidence = smoothstep(0.0, 0.08, edge) * (1.0 - smoothstep(0.6, 1.0, t1));
            confidence *= 1.0 - smoothstep(params.maxRoughness * 0.6, params.maxRoughness, roughness);
            if (hitDepth <= 0.0) { confidence = 0.0; }   // the sky: the probes have it
            hitColor = textureSampleLevel(sceneColor, linearClamp, huv, 0.0).rgb;
        }
    }
    let result = mix(fallback, hitColor, confidence);
    textureStore(reflectionOut, out, vec4f(result, confidence));
}
