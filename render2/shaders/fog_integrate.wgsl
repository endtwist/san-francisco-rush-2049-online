// render2/shaders/fog_integrate.wgsl — (after common.wgsl, fog.wgsl) front to back along each tile's ray

@group(0) @binding(1) var injected: texture_3d<f32>;
@group(0) @binding(2) var integratedOut: texture_storage_3d<rgba16float, write>;
@group(0) @binding(3) var<uniform> fogParams: FogParams;

@compute @workgroup_size(8, 8, 1)
fn cs_fog_integrate(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(integratedOut);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let uv = (vec2f(id.xy) + 0.5) / vec2f(size.xy);
    let ndc = vec2f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    // metres along the ray per metre of view depth
    let stretch = length(vec3f((ndc.x + frame.proj[2][0]) / frame.proj[0][0], (ndc.y + frame.proj[2][1]) / frame.proj[1][1], 1.0));
    var scattered = vec3f(0.0);
    var transmittance = 1.0;
    for (var z = 0u; z < size.z; z++) {
        let s = textureLoad(injected, vec3u(id.xy, z), 0);
        let len = (fog_slice_depth(f32(z + 1u), fogParams) - fog_slice_depth(f32(z), fogParams)) * stretch;
        let ext = max(s.a, 1e-7);
        let tr = exp(-ext * len);
        scattered += transmittance * (s.rgb - s.rgb * tr) / ext;
        transmittance *= tr;
        textureStore(integratedOut, vec3u(id.xy, z), vec4f(scattered, transmittance));
    }
}
