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
        let refl = textureLoad(reflection, pixel, 0);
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
