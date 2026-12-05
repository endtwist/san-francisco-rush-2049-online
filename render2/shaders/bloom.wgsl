// render2/shaders/bloom.wgsl — physically based bloom (Jimenez 2014): a 13-tap downsample chain (the first level's taps averaged
// with Karis weights so lone bright pixels do not sparkle), then a 3x3 tent upsample added level by level back up; the tone map
// mixes a small share of it into the image (energy conserving: no threshold)

@group(0) @binding(0) var linearClamp: sampler;
@group(0) @binding(1) var source: texture_2d<f32>;
@group(0) @binding(2) var destination: texture_storage_2d<rgba16float, write>;
@group(0) @binding(3) var smaller: texture_2d<f32>;   // the upsample's: the level below, already accumulated
// x: the highlights' threshold (Blender's glare, Bloom: a texel's colour scaled so its brightest channel is what lies over the threshold;
// below 0: none, the whole image blurred)
@group(0) @binding(4) var<uniform> bloomParams: vec4f;

fn karis(c: vec3f) -> f32 { return 1.0 / (1.0 + dot(c, vec3f(0.2126, 0.7152, 0.0722))); }

fn down13(uv: vec2f, texel: vec2f, first: bool) -> vec3f {
    let a = textureSampleLevel(source, linearClamp, uv + texel * vec2f(-2.0, -2.0), 0.0).rgb;
    let b = textureSampleLevel(source, linearClamp, uv + texel * vec2f(0.0, -2.0), 0.0).rgb;
    let c = textureSampleLevel(source, linearClamp, uv + texel * vec2f(2.0, -2.0), 0.0).rgb;
    let d = textureSampleLevel(source, linearClamp, uv + texel * vec2f(-2.0, 0.0), 0.0).rgb;
    let e = textureSampleLevel(source, linearClamp, uv, 0.0).rgb;
    let f = textureSampleLevel(source, linearClamp, uv + texel * vec2f(2.0, 0.0), 0.0).rgb;
    let g = textureSampleLevel(source, linearClamp, uv + texel * vec2f(-2.0, 2.0), 0.0).rgb;
    let h = textureSampleLevel(source, linearClamp, uv + texel * vec2f(0.0, 2.0), 0.0).rgb;
    let i = textureSampleLevel(source, linearClamp, uv + texel * vec2f(2.0, 2.0), 0.0).rgb;
    let j = textureSampleLevel(source, linearClamp, uv + texel * vec2f(-1.0, -1.0), 0.0).rgb;
    let k = textureSampleLevel(source, linearClamp, uv + texel * vec2f(1.0, -1.0), 0.0).rgb;
    let l = textureSampleLevel(source, linearClamp, uv + texel * vec2f(-1.0, 1.0), 0.0).rgb;
    let m = textureSampleLevel(source, linearClamp, uv + texel * vec2f(1.0, 1.0), 0.0).rgb;
    if (first) {
        let g0 = (a + b + d + e) * 0.25; let g1 = (b + c + e + f) * 0.25; let g2 = (d + e + g + h) * 0.25;
        let g3 = (e + f + h + i) * 0.25; let g4 = (j + k + l + m) * 0.25;
        let w0 = karis(g0); let w1 = karis(g1); let w2 = karis(g2); let w3 = karis(g3); let w4 = karis(g4);
        return (g0 * w0 * 0.125 + g1 * w1 * 0.125 + g2 * w2 * 0.125 + g3 * w3 * 0.125 + g4 * w4 * 0.5) /
               (w0 * 0.125 + w1 * 0.125 + w2 * 0.125 + w3 * 0.125 + w4 * 0.5);
    }
    return e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
}

@compute @workgroup_size(8, 8)
fn cs_bloom_first(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(destination);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let uv = (vec2f(id.xy) + 0.5) / vec2f(size);
    let texel = 1.0 / vec2f(textureDimensions(source));
    var v = min(down13(uv, texel, true), vec3f(6.0e4));
    if (bloomParams.x >= 0.0) {
        let mx = max(v.r, max(v.g, v.b));
        v = v * max(mx - bloomParams.x, 0.0) / max(mx, 1e-6);
    }
    textureStore(destination, id.xy, vec4f(v, 1.0));
}

@compute @workgroup_size(8, 8)
fn cs_bloom_down(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(destination);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let uv = (vec2f(id.xy) + 0.5) / vec2f(size);
    let texel = 1.0 / vec2f(textureDimensions(source));
    textureStore(destination, id.xy, vec4f(down13(uv, texel, false), 1.0));
}

@compute @workgroup_size(8, 8)
fn cs_bloom_up(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(destination);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let uv = (vec2f(id.xy) + 0.5) / vec2f(size);
    let t = 1.0 / vec2f(textureDimensions(smaller));
    var up = textureSampleLevel(smaller, linearClamp, uv, 0.0).rgb * 4.0;
    up += (textureSampleLevel(smaller, linearClamp, uv + vec2f(-t.x, 0.0), 0.0).rgb + textureSampleLevel(smaller, linearClamp, uv + vec2f(t.x, 0.0), 0.0).rgb +
           textureSampleLevel(smaller, linearClamp, uv + vec2f(0.0, -t.y), 0.0).rgb + textureSampleLevel(smaller, linearClamp, uv + vec2f(0.0, t.y), 0.0).rgb) * 2.0;
    up += textureSampleLevel(smaller, linearClamp, uv - t, 0.0).rgb + textureSampleLevel(smaller, linearClamp, uv + t, 0.0).rgb +
          textureSampleLevel(smaller, linearClamp, uv + vec2f(-t.x, t.y), 0.0).rgb + textureSampleLevel(smaller, linearClamp, uv + vec2f(t.x, -t.y), 0.0).rgb;
    let here = textureSampleLevel(source, linearClamp, uv, 0.0).rgb;
    textureStore(destination, id.xy, vec4f(here + up / 16.0, 1.0));
}
