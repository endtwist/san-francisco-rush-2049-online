// render2/shaders/cluster.wgsl — the light clusters: the view frustum cut into a grid (x, y tiles; exponential depth slices), each
// cluster listing the punctual lights whose range (and cone) reaches it. One invocation per cluster; the lists are packed with an
// atomic counter (reset to 0 each frame).

@group(0) @binding(0) var<uniform> frame: Frame;
@group(0) @binding(1) var<storage, read> lights: array<Light>;
@group(0) @binding(2) var<storage, read_write> clusterRanges: array<ClusterRange>;
@group(0) @binding(3) var<storage, read_write> clusterLights: array<u32>;
@group(0) @binding(4) var<storage, read_write> counter: atomic<u32>;

const MAX_PER_CLUSTER: u32 = 96u;

fn slice_depth(s: f32) -> f32 {
    let near = frame.clusterDepth.x;
    let far = frame.clusterDepth.y;
    return near * pow(far / near, s / f32(frame.clusterGrid.z));
}

fn view_point(ndc: vec2f, depth: f32) -> vec3f {
    return vec3f((ndc.x + frame.proj[2][0]) * depth / frame.proj[0][0], (ndc.y + frame.proj[2][1]) * depth / frame.proj[1][1], -depth);
}

// a cone (apex, axis, length, half angle) against a sphere: true when they cannot touch (Wronski 2017)
fn cone_misses(centre: vec3f, radius: f32, apex: vec3f, axis: vec3f, len: f32, cosAngle: f32, sinAngle: f32) -> bool {
    let v = centre - apex;
    let lenSq = dot(v, v);
    let v1 = dot(v, axis);
    let closest = cosAngle * sqrt(max(lenSq - v1 * v1, 0.0)) - v1 * sinAngle;
    return closest > radius || v1 > radius + len || v1 < -radius;
}

@compute @workgroup_size(64)
fn cs_clusters(@builtin(global_invocation_id) id: vec3u) {
    let g = frame.clusterGrid;
    let total = g.x * g.y * g.z;
    let c = id.x;
    if (c >= total) { return; }
    let x = c % g.x;
    let y = (c / g.x) % g.y;
    let z = c / (g.x * g.y);
    // the cluster's corners in view space (tile row 0 at the top of the screen)
    let u0 = f32(x) / f32(g.x) * 2.0 - 1.0;
    let u1 = f32(x + 1u) / f32(g.x) * 2.0 - 1.0;
    let v0 = 1.0 - f32(y + 1u) / f32(g.y) * 2.0;
    let v1 = 1.0 - f32(y) / f32(g.y) * 2.0;
    let d0 = slice_depth(f32(z));
    let d1 = slice_depth(f32(z + 1u));
    var lo = vec3f(1e30);
    var hi = vec3f(-1e30);
    for (var k = 0u; k < 8u; k++) {
        let ndc = vec2f(select(u0, u1, (k & 1u) != 0u), select(v0, v1, (k & 2u) != 0u));
        let p = view_point(ndc, select(d0, d1, (k & 4u) != 0u));
        lo = min(lo, p);
        hi = max(hi, p);
    }
    let centre = (lo + hi) * 0.5;
    let radius = length(hi - centre);
    var found: array<u32, 96>;
    var n = 0u;
    let count = g.w;
    for (var i = 0u; i < count; i++) {
        let l = lights[i];
        let p = (frame.view * vec4f(l.position, 1.0)).xyz;
        let closest = clamp(p, lo, hi);
        let d = p - closest;
        if (dot(d, d) > l.range * l.range) { continue; }
        if (l.kind != 0u) {
            let axis = normalize((frame.view * vec4f(l.direction, 0.0)).xyz);
            var cosA = 0.0;
            if (l.kind == 1u) { cosA = clamp(-l.spotOffset / l.spotScale, -1.0, 1.0); }
            let sinA = sqrt(max(1.0 - cosA * cosA, 0.0));
            if (cone_misses(centre, radius, p, axis, l.range, cosA, sinA)) { continue; }
        }
        if (n < MAX_PER_CLUSTER) { found[n] = i; n++; }
    }
    let offset = atomicAdd(&counter, n);
    let room = arrayLength(&clusterLights);
    var written = 0u;
    for (var i = 0u; i < n; i++) {
        if (offset + i < room) { clusterLights[offset + i] = found[i]; written++; }
    }
    clusterRanges[c] = ClusterRange(offset, written);
}
