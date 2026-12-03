// render2/shaders/probe_face.wgsl — (after common.wgsl, probe.wgsl) one cube face of a probe from its equirectangular image (the
// export's Cycles probes: the sky's projection)

@group(0) @binding(0) var equirect: texture_2d<f32>;
@group(0) @binding(1) var linearClamp: sampler;
struct FaceParams { face: u32, pad0: u32, pad1: u32, pad2: u32 };
@group(0) @binding(2) var<uniform> params: FaceParams;

@vertex
fn vs_face(@builtin(vertex_index) i: u32) -> FullscreenOut {
    let p = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
    var o: FullscreenOut;
    o.clip = vec4f(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = vec2f(p.x, 1.0 - p.y);
    return o;
}

@fragment
fn fs_face(in: FullscreenOut) -> @location(0) vec4f {
    let d = face_direction(params.face, in.uv);
    return vec4f(textureSampleLevel(equirect, linearClamp, equirect_uv(d), 0.0).rgb, 1.0);
}
