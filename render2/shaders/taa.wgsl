// render2/shaders/taa.wgsl — temporal anti-aliasing: last frame's resolved image, reprojected by the motion vectors (the nearest
// depth's in a 3x3, so edges carry their own motion), sampled with a Catmull-Rom filter, clipped to the current neighbourhood's
// colour box (YCoCg, mean +- variance) and blended in a luminance-weighted space (bright highlights do not flicker)

@group(0) @binding(0) var<uniform> frame: Frame;
@group(0) @binding(1) var current: texture_2d<f32>;
@group(0) @binding(2) var history: texture_2d<f32>;
@group(0) @binding(3) var motion: texture_2d<f32>;
@group(0) @binding(4) var depthTexture: texture_depth_2d;
@group(0) @binding(5) var linearClamp: sampler;
@group(0) @binding(6) var resolved: texture_storage_2d<rgba16float, write>;

struct TaaParams { blend: f32, historyValid: f32, pad0: f32, pad1: f32 };
@group(0) @binding(7) var<uniform> params: TaaParams;

fn to_ycocg(c: vec3f) -> vec3f {
    return vec3f(c.r * 0.25 + c.g * 0.5 + c.b * 0.25, c.r * 0.5 - c.b * 0.5, -c.r * 0.25 + c.g * 0.5 - c.b * 0.25);
}
fn from_ycocg(c: vec3f) -> vec3f { return vec3f(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
fn compress(c: vec3f) -> vec3f { return c / (1.0 + luminance(c)); }
fn expand(c: vec3f) -> vec3f { return c / max(1.0 - luminance(c), 1e-4); }

fn history_catmull_rom(uv: vec2f) -> vec3f {
    let size = vec2f(textureDimensions(history));
    let p = uv * size - 0.5;
    let f = fract(p);
    let base = floor(p) + 0.5;
    let w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    let w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    let w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    let w3 = f * f * (-0.5 + 0.5 * f);
    let w12 = w1 + w2;
    let t12 = (base + w2 / w12) / size;
    let t0 = (base - 1.0) / size;
    let t3 = (base + 2.0) / size;
    var c = vec3f(0.0);
    c += textureSampleLevel(history, linearClamp, vec2f(t12.x, t0.y), 0.0).rgb * w12.x * w0.y;
    c += textureSampleLevel(history, linearClamp, vec2f(t0.x, t12.y), 0.0).rgb * w0.x * w12.y;
    c += textureSampleLevel(history, linearClamp, vec2f(t12.x, t12.y), 0.0).rgb * w12.x * w12.y;
    c += textureSampleLevel(history, linearClamp, vec2f(t3.x, t12.y), 0.0).rgb * w3.x * w12.y;
    c += textureSampleLevel(history, linearClamp, vec2f(t12.x, t3.y), 0.0).rgb * w12.x * w3.y;
    let w = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(c / w, vec3f(0.0));
}

@compute @workgroup_size(8, 8)
fn cs_taa(@builtin(global_invocation_id) id: vec3u) {
    let size = vec2i(textureDimensions(resolved));
    if (i32(id.x) >= size.x || i32(id.y) >= size.y) { return; }
    let pixel = vec2i(id.xy);
    var m1 = vec3f(0.0);
    var m2 = vec3f(0.0);
    var closest = 0.0;
    var closestPixel = pixel;
    let centre = compress(textureLoad(current, pixel, 0).rgb);
    for (var y = -1; y <= 1; y++) {
        for (var x = -1; x <= 1; x++) {
            let q = clamp(pixel + vec2i(x, y), vec2i(0), size - 1);
            let c = to_ycocg(compress(textureLoad(current, q, 0).rgb));
            m1 += c;
            m2 += c * c;
            let d = textureLoad(depthTexture, q, 0);
            if (d > closest) { closest = d; closestPixel = q; }   // reversed z: the nearest is the largest
        }
    }
    let mean = m1 / 9.0;
    let sigma = sqrt(max(m2 / 9.0 - mean * mean, vec3f(0.0)));
    let lo = mean - sigma * 1.25;
    let hi = mean + sigma * 1.25;
    let mv = textureLoad(motion, closestPixel, 0).xy;
    let uv = (vec2f(pixel) + 0.5) * frame.screen.zw;
    let prevUv = uv - mv;
    var result = centre;
    if (params.historyValid > 0.5 && all(prevUv >= vec2f(0.0)) && all(prevUv <= vec2f(1.0))) {
        var h = to_ycocg(compress(history_catmull_rom(prevUv)));
        // clip toward the mean (not clamp): keeps the hue of the history
        let dir = h - mean;
        let extent = max(hi - mean, vec3f(1e-5));
        let units = abs(dir / extent);
        let k = max(units.x, max(units.y, units.z));
        if (k > 1.0) { h = mean + dir / k; }
        // a moving pixel keeps less history (less ghosting)
        let speed = length(mv * frame.screen.xy);
        let blend = params.blend * mix(1.0, 0.8, clamp(speed / 16.0, 0.0, 1.0));
        result = mix(centre, from_ycocg(h), blend);
    }
    textureStore(resolved, pixel, vec4f(expand(result), 1.0));
}
