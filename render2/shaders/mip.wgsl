// render2/shaders/mip.wgsl — one mip level from the level above: the bilinear sample at the centre of each 2x2 block is their mean

struct FullscreenOut { @builtin(position) clip: vec4f, @location(0) uv: vec2f };

@vertex
fn vs_fullscreen(@builtin(vertex_index) i: u32) -> FullscreenOut {
    let p = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
    var o: FullscreenOut;
    o.clip = vec4f(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = vec2f(p.x, 1.0 - p.y);
    return o;
}

@group(0) @binding(0) var linearClamp: sampler;
@group(0) @binding(1) var source: texture_2d<f32>;

@fragment
fn fs_mip(in: FullscreenOut) -> @location(0) vec4f {
    return textureSampleLevel(source, linearClamp, in.uv, 0.0);
}
