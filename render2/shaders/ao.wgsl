// render2/shaders/ao.wgsl — screen-space ambient occlusion at half resolution: a normal-oriented hemisphere of samples around each
// point, compared against the depth buffer, rotated per pixel and per frame (TAA averages the noise)

@group(0) @binding(0) var<uniform> frame: Frame;
@group(0) @binding(1) var depthTexture: texture_depth_2d;
@group(0) @binding(2) var normals: texture_2d<f32>;
@group(0) @binding(3) var aoOut: texture_storage_2d<rgba8unorm, write>;

struct AoParams { radius: f32, strength: f32, pad0: f32, pad1: f32 };
@group(0) @binding(4) var<uniform> params: AoParams;

fn view_position(pixel: vec2i) -> vec3f {
    let d = textureLoad(depthTexture, pixel, 0);
    let depth = frame.eye.w / max(d, 1e-7);
    let uv = (vec2f(pixel) + 0.5) * frame.screen.zw;
    let ndc = vec2f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    return vec3f((ndc.x + frame.proj[2][0]) * depth / frame.proj[0][0], (ndc.y + frame.proj[2][1]) * depth / frame.proj[1][1], -depth);
}

@compute @workgroup_size(8, 8)
fn cs_ao(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(aoOut);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let full = vec2i(id.xy) * 2 + vec2i(i32(u32(frame.settings2.y) & 1u), i32((u32(frame.settings2.y) >> 1u) & 1u));
    let fullSize = vec2i(textureDimensions(depthTexture));
    let pixel = clamp(full, vec2i(0), fullSize - 1);
    let d = textureLoad(depthTexture, pixel, 0);
    if (d <= 0.0) { textureStore(aoOut, id.xy, vec4f(1.0)); return; }
    let p = view_position(pixel);
    let n = normalize((frame.view * vec4f(textureLoad(normals, pixel, 0).xyz, 0.0)).xyz);
    let angle = ign(vec2f(id.xy), frame.settings2.y) * 2.0 * PI;
    let rnd = vec3f(cos(angle), sin(angle), 0.0);
    let t = normalize(rnd - n * dot(rnd, n));
    let b = cross(n, t);
    var occlusion = 0.0;
    let samples = 12u;
    for (var i = 0u; i < samples; i++) {
        // a cosine-ish spread over the hemisphere, denser near the point
        let fi = f32(i) + 0.5;
        let r = sqrt(fi / f32(samples));
        let phi = fi * 2.39996323;
        let h = vec3f(r * cos(phi), r * sin(phi), sqrt(max(1.0 - r * r, 0.0)));
        let scale = mix(0.15, 1.0, (fi / f32(samples)) * (fi / f32(samples)));
        let s = p + (t * h.x + b * h.y + n * h.z) * params.radius * scale;
        let clip = frame.proj * vec4f(s, 1.0);
        if (clip.w <= 0.0) { continue; }
        let uv = vec2f(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
        if (any(uv < vec2f(0.0)) || any(uv > vec2f(1.0))) { continue; }
        let q = view_position(vec2i(uv * vec2f(fullSize)));
        let range = smoothstep(0.0, 1.0, params.radius / max(abs(p.z - q.z), 1e-4));
        occlusion += select(0.0, 1.0, q.z >= s.z + 0.02) * range;
    }
    let ao = pow(clamp(1.0 - occlusion / f32(samples), 0.0, 1.0), params.strength);
    textureStore(aoOut, id.xy, vec4f(ao, ao, ao, 1.0));
}
