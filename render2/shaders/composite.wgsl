// render2/shaders/composite.wgsl — the lit image: the forward pass's radiance, plus the environment's specular (reflections pass
// radiance times the forward pass's split-sum weight), the sky where nothing was drawn, then the fog (froxels at the pixel's depth)

@group(0) @binding(0) var<uniform> frame: Frame;
@group(0) @binding(1) var hdr: texture_2d<f32>;
@group(0) @binding(2) var specular: texture_2d<f32>;
@group(0) @binding(3) var reflection: texture_2d<f32>;
@group(0) @binding(4) var depthTexture: texture_depth_2d;
@group(0) @binding(5) var froxels: texture_3d<f32>;
@group(0) @binding(6) var sky: texture_2d<f32>;
@group(0) @binding(7) var linearClamp: sampler;
@group(0) @binding(8) var litOut: texture_storage_2d<rgba16float, write>;

struct FogParams { near: f32, far: f32, slices: f32, pad: f32 };
@group(0) @binding(9) var<uniform> fogParams: FogParams;

// the reflections' noise (GGX-scattered rays) spread over a disc that grows with the roughness, weighted by depth likeness: a rough
// surface's reflection is blurry anyway, a mirror's keeps its pixel
fn resolve_reflection(fullPixel: vec2i, d: f32, roughness: f32) -> vec4f {
    // the reflections are at half resolution: this pixel's texel, and a disc of its neighbours there
    let size = vec2i(textureDimensions(reflection));
    let pixel = min(fullPixel / 2, size - 1);
    let centre = textureLoad(reflection, pixel, 0);
    let radius = clamp(roughness * 12.0, 0.0, 6.0);
    if (radius < 0.75) {
        let uv = (vec2f(fullPixel) + 0.5) * frame.screen.zw;
        return textureSampleLevel(reflection, linearClamp, uv, 0.0);
    }
    let rotation = ign(vec2f(pixel), frame.settings2.y) * 6.2831853;
    var sum = centre;
    var weight = 1.0;
    let depth = frame.eye.w / d;
    for (var i = 0u; i < 12u; i++) {
        let fi = f32(i) + 0.5;
        let a = fi * 2.39996323 + rotation;
        let r = sqrt(fi / 12.0) * radius;
        let q = clamp(pixel + vec2i(vec2f(cos(a), sin(a)) * r), vec2i(0), size - 1);
        let qd = textureLoad(depthTexture, min(q * 2, vec2i(textureDimensions(depthTexture)) - 1), 0);
        if (qd <= 0.0) { continue; }
        let w = exp(-abs(frame.eye.w / qd - depth) / (0.05 * depth + 0.05));
        sum += textureLoad(reflection, q, 0) * w;
        weight += w;
    }
    return sum / weight;
}

@compute @workgroup_size(8, 8)
fn cs_composite(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(litOut);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let pixel = vec2i(id.xy);
    let uv = (vec2f(pixel) + 0.5) * frame.screen.zw;
    let d = textureLoad(depthTexture, pixel, 0);
    var color: vec3f;
    var depth: f32;
    let dv = u32(frame.settings.w);
    if (d <= 0.0) {
        let ndc = vec2f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        let far = frame.invViewProj * vec4f(ndc, 1e-6, 1.0);
        let dir = normalize(far.xyz / far.w - frame.eye.xyz);
        color = textureSampleLevel(sky, linearClamp, equirect_uv(dir), 0.0).rgb * frame.skyAmbient.w;
        depth = 1e6;
    } else {
        let spec = textureLoad(specular, pixel, 0).rgb;
        let refl = resolve_reflection(pixel, d, textureLoad(specular, pixel, 0).a);
        color = textureLoad(hdr, pixel, 0).rgb;
        if (dv == 0u) { color += spec * refl.rgb; }
        if (dv == 6u) { color = refl.rgb * spec + vec3f(0.0, refl.a * 0.02, 0.0); }
        depth = frame.eye.w / d;
    }
    if (frame.fogBox.w > 0.0 && (dv == 0u || dv == 8u)) {
        let w = clamp(log(max(depth, 1e-3) / fogParams.near) / log(fogParams.far / fogParams.near), 0.0, 1.0);
        let fog = textureSampleLevel(froxels, linearClamp, vec3f(uv, w - 0.5 / fogParams.slices), 0.0);
        color = color * fog.a + fog.rgb;
        if (dv == 8u) { color = fog.rgb; }
    }
    textureStore(litOut, pixel, vec4f(color, 1.0));
}
