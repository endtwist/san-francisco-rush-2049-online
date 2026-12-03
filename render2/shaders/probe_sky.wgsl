// render2/shaders/probe_sky.wgsl — (after common.wgsl, probe.wgsl) the sky behind a probe capture: where the depth is still clear

@group(0) @binding(0) var<uniform> frame: Frame;
@group(0) @binding(1) var sky: texture_2d<f32>;
@group(0) @binding(2) var linearClamp: sampler;

@vertex
fn vs_sky(@builtin(vertex_index) i: u32) -> FullscreenOut {
    let p = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
    var o: FullscreenOut;
    o.clip = vec4f(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = vec2f(p.x, 1.0 - p.y);
    return o;
}

struct SkyOut { @location(0) color: vec4f, @location(1) specular: vec4f };

@fragment
fn fs_sky(in: FullscreenOut) -> SkyOut {
    let ndc = vec2f(in.uv.x * 2.0 - 1.0, 1.0 - in.uv.y * 2.0);
    let far = frame.invViewProj * vec4f(ndc, 1e-6, 1.0);
    let dir = normalize(far.xyz / far.w - frame.eye.xyz);
    var o: SkyOut;
    o.color = vec4f(textureSampleLevel(sky, linearClamp, equirect_uv(dir), 0.0).rgb * frame.skyAmbient.w, 1.0);
    o.specular = vec4f(0.0);
    return o;
}
