// render2/shaders/probe.wgsl — image-based lighting's precomputation: the split-sum BRDF table, the reflection probes' GGX
// prefiltering (one mip per roughness), and the sky drawn behind a probe capture

struct FullscreenOut { @builtin(position) clip: vec4f, @location(0) uv: vec2f };

fn radical_inverse(i: u32) -> f32 {
    var b = (i << 16u) | (i >> 16u);
    b = ((b & 0x55555555u) << 1u) | ((b & 0xAAAAAAAAu) >> 1u);
    b = ((b & 0x33333333u) << 2u) | ((b & 0xCCCCCCCCu) >> 2u);
    b = ((b & 0x0F0F0F0Fu) << 4u) | ((b & 0xF0F0F0F0u) >> 4u);
    b = ((b & 0x00FF00FFu) << 8u) | ((b & 0xFF00FF00u) >> 8u);
    return f32(b) * 2.3283064365386963e-10;
}

fn ggx_half(xi: vec2f, n: vec3f, a: f32) -> vec3f {
    let phi = 2.0 * PI * xi.x;
    let cosT = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
    let sinT = sqrt(max(1.0 - cosT * cosT, 0.0));
    let up = select(vec3f(1.0, 0.0, 0.0), vec3f(0.0, 0.0, 1.0), abs(n.z) < 0.999);
    let t = normalize(cross(up, n));
    let b = cross(n, t);
    return normalize(t * (sinT * cos(phi)) + b * (sinT * sin(phi)) + n * cosT);
}

// a cube face's texel to its direction (WebGPU's cube convention)
fn face_direction(face: u32, uv: vec2f) -> vec3f {
    let u = uv.x * 2.0 - 1.0;
    let v = uv.y * 2.0 - 1.0;
    switch (face) {
        case 0u: { return normalize(vec3f(1.0, -v, -u)); }
        case 1u: { return normalize(vec3f(-1.0, -v, u)); }
        case 2u: { return normalize(vec3f(u, 1.0, v)); }
        case 3u: { return normalize(vec3f(u, -1.0, -v)); }
        case 4u: { return normalize(vec3f(u, -v, 1.0)); }
        default: { return normalize(vec3f(-u, -v, -1.0)); }
    }
}
