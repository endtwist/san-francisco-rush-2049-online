// render2/shaders/probe_brdf.wgsl — (after common.wgsl, probe.wgsl) the split-sum table: x = n.v, y = roughness -> (scale, bias) of F0

@group(0) @binding(0) var lutOut: texture_storage_2d<rgba16float, write>;

@compute @workgroup_size(8, 8)
fn cs_brdf_lut(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(lutOut);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let nv = max((f32(id.x) + 0.5) / f32(size.x), 1e-3);
    let roughness = (f32(id.y) + 0.5) / f32(size.y);
    let a = roughness * roughness;
    let v = vec3f(sqrt(1.0 - nv * nv), 0.0, nv);
    let n = vec3f(0.0, 0.0, 1.0);
    var scale = 0.0;
    var bias = 0.0;
    let samples = 512u;
    for (var i = 0u; i < samples; i++) {
        let h = ggx_half(vec2f(f32(i) / f32(samples), radical_inverse(i)), n, a);
        let l = 2.0 * dot(v, h) * h - v;
        let nl = clamp(l.z, 0.0, 1.0);
        let nh = clamp(h.z, 0.0, 1.0);
        let vh = clamp(dot(v, h), 0.0, 1.0);
        if (nl > 0.0) {
            let g = v_smith(nv, nl, a) * 4.0 * nl * vh / max(nh, 1e-4);
            let fc = pow(1.0 - vh, 5.0);
            scale += (1.0 - fc) * g;
            bias += fc * g;
        }
    }
    textureStore(lutOut, id.xy, vec4f(scale / f32(samples), bias / f32(samples), 0.0, 1.0));
}
