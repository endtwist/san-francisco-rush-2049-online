// render2/shaders/probe_prefilter.wgsl — (after common.wgsl, probe.wgsl) one roughness level of the probes: GGX-weighted samples of
// the captured radiance, each from the source mip its solid angle covers (Karis 2013, filtered importance sampling)

@group(0) @binding(0) var source: texture_cube_array<f32>;
@group(0) @binding(1) var linearClamp: sampler;
@group(0) @binding(2) var prefiltered: texture_storage_2d_array<rgba16float, write>;

struct PrefilterParams { roughness: f32, sourceSize: f32, sourceLevels: f32, pad: f32 };
@group(0) @binding(3) var<uniform> params: PrefilterParams;

@compute @workgroup_size(8, 8, 1)
fn cs_prefilter(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(prefiltered);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let layer = id.z;
    let probe = layer / 6u;
    let n = face_direction(layer % 6u, (vec2f(id.xy) + 0.5) / vec2f(size));
    let a = max(params.roughness * params.roughness, 1e-3);
    if (params.roughness < 0.01) {
        textureStore(prefiltered, id.xy, layer, vec4f(textureSampleLevel(source, linearClamp, n, probe, 0.0).rgb, 1.0));
        return;
    }
    var sum = vec3f(0.0);
    var weight = 0.0;
    let samples = 96u;
    let texelSolidAngle = 4.0 * PI / (6.0 * params.sourceSize * params.sourceSize);
    for (var i = 0u; i < samples; i++) {
        let h = ggx_half(vec2f(f32(i) / f32(samples), radical_inverse(i)), n, a);
        let l = normalize(2.0 * dot(n, h) * h - n);
        let nl = dot(n, l);
        if (nl <= 0.0) { continue; }
        let nh = max(dot(n, h), 0.0);
        let pdf = d_ggx(nh, a) * 0.25;
        let sampleSolidAngle = 1.0 / (f32(samples) * pdf + 1e-4);
        let lod = clamp(0.5 * log2(sampleSolidAngle / texelSolidAngle) + 1.0, 0.0, params.sourceLevels - 1.0);
        sum += textureSampleLevel(source, linearClamp, l, probe, lod).rgb * nl;
        weight += nl;
    }
    textureStore(prefiltered, id.xy, layer, vec4f(sum / max(weight, 1e-4), 1.0));
}
