// render2/shaders/tonemap.wgsl — the output: the resolved HDR image with a share of the bloom, Blender's exposure, then Blender's
// view transform and look (AgX, Punchy) as a 3D LUT baked from Blender itself (tools/render2/agx_lut.py: log2-spaced axes), a
// light dither, written display-encoded to the canvas

struct FullscreenOut { @builtin(position) clip: vec4f, @location(0) uv: vec2f };

@vertex
fn vs_fullscreen(@builtin(vertex_index) i: u32) -> FullscreenOut {
    let p = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
    var o: FullscreenOut;
    o.clip = vec4f(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = vec2f(p.x, 1.0 - p.y);
    return o;
}

@group(0) @binding(0) var<uniform> frame: Frame;
@group(0) @binding(1) var scene: texture_2d<f32>;
@group(0) @binding(2) var bloom: texture_2d<f32>;
@group(0) @binding(3) var lut: texture_3d<f32>;
@group(0) @binding(4) var linearClamp: sampler;

struct ToneParams { bloom: f32, logMin: f32, logMax: f32, lutSize: f32, contrast: f32, saturation: f32, raw: f32, bloomLevels: f32,
                    overlay: f32, pad0: f32, pad1: f32, pad2: f32 };
@group(0) @binding(5) var<uniform> params: ToneParams;
// the host's 2D layer over the picture (the game's HUD: its WebGL canvas copied in, premultiplied, display-encoded), pixel for pixel
@group(0) @binding(6) var overlay: texture_2d<f32>;

@fragment
fn fs_tonemap(in: FullscreenOut) -> @location(0) vec4f {
    let pixel = vec2i(in.clip.xy);
    var c = textureLoad(scene, pixel, 0).rgb;
    let b = textureSampleLevel(bloom, linearClamp, in.uv, 0.0).rgb / max(params.bloomLevels, 1.0);   // the chain sums its levels
    // Blender's glare (bloom_add > 0: the highlights' blur added at that strength), else a share of the whole image's blur mixed in
    c = select(mix(c, b, params.bloom), c + b * params.pad0, params.pad0 > 0.0);
    c *= frame.settings.x;
    var out: vec3f;
    if (params.raw > 0.5) {
        out = pow(clamp(c, vec3f(0.0), vec3f(1.0)), vec3f(1.0 / 2.2));
    } else {
        let t = clamp((log2(max(c, vec3f(1e-10))) - params.logMin) / (params.logMax - params.logMin), vec3f(0.0), vec3f(1.0));
        let coord = t * (params.lutSize - 1.0) / params.lutSize + 0.5 / params.lutSize;
        out = textureSampleLevel(lut, linearClamp, coord, 0.0).rgb;
    }
    // the grade (identity at contrast 1, saturation 1)
    let grey = dot(out, vec3f(0.2126, 0.7152, 0.0722));
    out = mix(vec3f(grey), out, params.saturation);
    out = clamp((out - 0.5) * params.contrast + 0.5, vec3f(0.0), vec3f(1.0));
    let n = ign(in.clip.xy, frame.settings2.y) - 0.5;
    var result = out + n / 255.0;
    if (params.overlay > 0.5) {
        let o = textureLoad(overlay, min(pixel, vec2i(textureDimensions(overlay)) - 1), 0);
        result = o.rgb + result * (1.0 - o.a);
    }
    return vec4f(result, 1.0);
}
