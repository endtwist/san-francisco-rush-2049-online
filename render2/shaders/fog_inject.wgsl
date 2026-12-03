// render2/shaders/fog_inject.wgsl — (after common.wgsl, fog.wgsl) each froxel's scattered light and extinction

@group(0) @binding(1) var<storage, read> lights: array<Light>;
@group(0) @binding(2) var<storage, read> clusterRanges: array<ClusterRange>;
@group(0) @binding(3) var<storage, read> clusterLights: array<u32>;
@group(0) @binding(4) var shadowMap: texture_depth_2d_array;
@group(0) @binding(5) var shadowSampler: sampler_comparison;
@group(0) @binding(6) var injectOut: texture_storage_3d<rgba16float, write>;
@group(0) @binding(7) var<uniform> fogParams: FogParams;
@group(0) @binding(8) var<storage, read> lightFaces: array<LightFace>;
@group(0) @binding(9) var lightShadowAtlas: texture_depth_2d;

fn moon_visibility(world: vec3f, viewDepth: f32) -> f32 {
    let count = u32(frame.cascadeSplits.w);
    if (count == 0u) { return 1.0; }
    var c = 0u;
    loop {
        if (c + 1u >= count || viewDepth < frame.cascadeSplits[c]) { break; }
        c += 1u;
    }
    let p = frame.cascade[c] * vec4f(world, 1.0);
    let uv = p.xy * vec2f(0.5, -0.5) + 0.5;
    if (any(uv < vec2f(0.0)) || any(uv > vec2f(1.0)) || p.z > 1.0) { return 1.0; }
    return textureSampleCompareLevel(shadowMap, shadowSampler, uv, i32(c), p.z - 0.002);
}

@compute @workgroup_size(8, 8, 1)
fn cs_fog_inject(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(injectOut);
    if (any(id >= size)) { return; }
    let uv = (vec2f(id.xy) + 0.5) / vec2f(size.xy);
    let depth = fog_slice_depth(f32(id.z) + 0.5, fogParams);
    let ndc = vec2f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    let viewP = vec3f((ndc.x + frame.proj[2][0]) * depth / frame.proj[0][0], (ndc.y + frame.proj[2][1]) * depth / frame.proj[1][1], -depth);
    let world = (frame.invView * vec4f(viewP, 1.0)).xyz;
    let extinction = fog_extinction(world.y);
    if (extinction <= 0.0) { textureStore(injectOut, id, vec4f(0.0)); return; }
    let viewRay = normalize(world - frame.eye.xyz);
    let g = frame.fogBox.z;
    var light = vec3f(0.0);
    let range = clusterRanges[cluster_index(uv * frame.screen.xy, depth)];
    for (var i = 0u; i < range.count; i++) {
        let l = lights[clusterLights[range.offset + i]];
        let toLight = l.position - world;
        let d = length(toLight);
        if (d > l.range) { continue; }
        let ld = toLight / max(d, 1e-4);
        let index = clusterLights[range.offset + i];
        light += emission_towards(l, -ld) * falloff(d, l.range) * phase_hg(dot(ld, viewRay), g) * light_shadow(index, world, vec3f(0.0));
    }
    if (frame.moonDirection.w > 0.0) {
        light += frame.moonIrradiance.rgb * phase_hg(dot(frame.moonDirection.xyz, viewRay), g) * moon_visibility(world, depth);
    }
    light += frame.skyAmbient.rgb * frame.fogAlbedo.w;
    let scattering = extinction * frame.fogAlbedo.rgb;
    textureStore(injectOut, id, vec4f(scattering * light, extinction));
}
