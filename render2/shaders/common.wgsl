// render2/shaders/common.wgsl — shared by every scene pass: the frame's uniforms, the lights, the BRDF.
// Units: radiometric, as Blender's Cycles renders them (a light of P watts has intensity P / 4pi W/sr; glTF candela / 683), so the
// HDR targets hold what Cycles would, and the tone map applies Blender's exposure and view transform.

const PI: f32 = 3.14159265359;
const MAX_PROBES: u32 = 8u;
const CASCADES: u32 = 3u;

struct Frame {
    view: mat4x4f,
    proj: mat4x4f,
    viewProj: mat4x4f,              // jittered (TAA)
    invViewProj: mat4x4f,
    prevViewProj: mat4x4f,          // last frame's, unjittered
    invProj: mat4x4f,
    invView: mat4x4f,
    unjitteredViewProj: mat4x4f,
    cascade: array<mat4x4f, 3>,     // the moon's shadow cascades (world -> shadow clip)
    cascadeSplits: vec4f,           // view depth (metres) where each cascade ends; w: cascade count
    eye: vec4f,                     // world eye; w: near plane
    screen: vec4f,                  // width, height, 1/width, 1/height
    jitter: vec4f,                  // this frame's jitter (NDC) xy, last frame's zw
    moonDirection: vec4f,           // towards the moon (unit); w: 1 when it lights
    moonIrradiance: vec4f,          // rgb W/m2 at normal incidence
    clusterGrid: vec4u,             // clusters x, y, z; light count
    clusterDepth: vec4f,            // near, far, slices / log(far / near), -slices * log(near) / log(far / near)
    fog: vec4f,                     // extinction per metre at the bottom height, at the top height; bottom height, top height
    fogBox: vec4f,                  // the fog's lowest and highest y; phase anisotropy g; density scale (0: no fog)
    fogAlbedo: vec4f,               // scattering colour; w: the sky light's share in the fog
    skyAmbient: vec4f,              // the sky's mean radiance rgb; w: the sky texture's intensity scale
    settings: vec4f,                // exposure (linear), GI scale, emissive scale, debug view
    settings2: vec4f,               // time (s), frame index, capture mode (1: probe capture: no screen-space inputs), road wetness
    probeInfo: vec4f,               // probe count, specular intensity, diffuse from probes, light radius (m)
    probes: array<vec4f, 8>,        // probe position xyz, influence radius w
    cars: vec4f,                    // x: the cars' fill (their albedo's own light, as the game's look lights its cars); y: first object of the cards;
                                    // z: the street's fill (W/m2, scene.wgsl)
    contactInfo: vec4f,             // the tyres' contact shadows (r2_contact.c): x count, y darkness
    contacts: array<vec4f, 64>,     // per shadow: centre x, ground y, centre z, strength; forward x, forward z, half length, half width
};


struct Light {
    position: vec3f,
    range: f32,
    radiance: vec3f,                // colour * intensity (W/sr)
    kind: u32,                      // 0 point, 1 spot, 2 area-like (a Blender area light exported as a spot: cosine lobe)
    direction: vec3f,               // where it points
    spotScale: f32,                 // 1 / (cos inner - cos outer)
    spotOffset: f32,                // -cos outer * spotScale
    radius: f32,                    // the emitter's radius (soft specular)
    pad0: f32,
    near: f32,                      // the distance (m) its light stops growing at, nearer than which it is not brighter (0: 10 cm)
};

struct ClusterRange { offset: u32, count: u32 };

fn luminance(c: vec3f) -> f32 { return dot(c, vec3f(0.2126, 0.7152, 0.0722)); }

// ---------------------------------------------------------------- BRDF (GGX, height-correlated Smith, Schlick)

fn d_ggx(nh: f32, a: f32) -> f32 {
    let a2 = a * a;
    let d = nh * nh * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

fn v_smith(nv: f32, nl: f32, a: f32) -> f32 {
    let a2 = a * a;
    let gv = nl * sqrt(nv * nv * (1.0 - a2) + a2);
    let gl = nv * sqrt(nl * nl * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-5);
}

fn f_schlick(f0: vec3f, vh: f32) -> vec3f {
    let f = pow(1.0 - vh, 5.0);
    return f0 + (vec3f(1.0) - f0) * f;
}

// a sphere light's specular: the representative point on the sphere nearest the reflection ray (Karis 2013), its energy normalised
fn light_vector(l: Light, p: vec3f, r: vec3f) -> vec4f {
    let toLight = l.position - p;
    let centre = toLight - dot(toLight, r) * r;
    let closest = toLight - centre * clamp(l.radius / max(length(centre), 1e-4), 0.0, 1.0);
    return vec4f(normalize(closest), length(toLight));
}

fn falloff_near(distance: f32, range: f32, near: f32) -> f32 {
    let d2 = max(distance * distance, near * near);
    let x = distance / range;
    let w = clamp(1.0 - x * x * x * x, 0.0, 1.0);
    return w * w / max(d2, 0.01);
}
fn falloff(distance: f32, range: f32) -> f32 { return falloff_near(distance, range, 0.0); }

// a light's intensity towards p (W/sr times the cone), without the 1 / d^2
fn emission_towards(l: Light, fromLight: vec3f) -> vec3f {
    let cd = dot(l.direction, fromLight);
    if (l.kind == 1u) {
        let t = clamp(cd * l.spotScale + l.spotOffset, 0.0, 1.0);
        return l.radiance * t * t;
    }
    if (l.kind == 2u) { return l.radiance * max(cd, 0.0); }
    return l.radiance;
}

struct Surface {
    position: vec3f,
    normal: vec3f,
    view: vec3f,          // towards the eye
    albedo: vec3f,        // diffuse colour (base colour * (1 - metallic))
    f0: vec3f,
    roughness: f32,       // perceptual
};

// direct light from one punctual light: diffuse (Lambert) + specular (GGX), radiance towards the eye
fn shade_light(s: Surface, l: Light) -> vec3f {
    let toLight = l.position - s.position;
    let d = length(toLight);
    if (d > l.range) { return vec3f(0.0); }
    let ld = toLight / max(d, 1e-4);
    let nl = dot(s.normal, ld);
    if (nl <= 0.0) { return vec3f(0.0); }
    let intensity = emission_towards(l, -ld) * falloff_near(d, l.range, l.near);
    let a = max(s.roughness * s.roughness, 0.002);
    let r = reflect(-s.view, s.normal);
    let lv = light_vector(l, s.position, r);
    let ls = lv.xyz;
    let h = normalize(ls + s.view);
    let nv = max(dot(s.normal, s.view), 1e-4);
    let nls = max(dot(s.normal, ls), 0.0);
    let nh = max(dot(s.normal, h), 0.0);
    let vh = max(dot(s.view, h), 0.0);
    // the sphere's widening of the lobe (energy conservation for the representative point)
    let aPrime = clamp(a + l.radius / (2.0 * max(d, 1e-3)), 0.0, 1.0);
    let norm = (a / aPrime) * (a / aPrime);
    let spec = d_ggx(nh, a) * norm * v_smith(nv, nls, a) * f_schlick(s.f0, vh) * nls;
    let diffuse = s.albedo / PI * nl;
    var specular = intensity * spec;
    if (l.kind == 2u) {
        // an area light (a Blender area light exported as a spot): its reflection no brighter than its emitter's own radiance (a disc of
        // its radius giving its intensity: I / (pi r^2)) times the Fresnel -- close to the wet road the point's 1 / d^2 glint blew out
        // where Cycles shows the board's broad sheen
        let cap = emission_towards(l, -ld) / (PI * l.radius * l.radius) * f_schlick(s.f0, vh);
        specular = min(specular, cap);
    }
    return intensity * diffuse + specular;
}

// ---------------------------------------------------------------- sky: equirectangular HDR

fn equirect_uv(d: vec3f) -> vec2f {
    // glTF -z at the image centre (Blender's equirect: -y forward -> glTF +z ... the export's camera faces Blender +y = glTF -z)
    let u = atan2(d.x, -d.z) / (2.0 * PI) + 0.5;
    let v = acos(clamp(d.y, -1.0, 1.0)) / PI;
    return vec2f(u, v);
}

fn octahedral_encode(n: vec3f) -> vec2f {
    let p = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0.0) { return (1.0 - abs(p.yx)) * select(vec2f(-1.0), vec2f(1.0), p >= vec2f(0.0)); }
    return p;
}

fn octahedral_decode(e: vec2f) -> vec3f {
    var n = vec3f(e, 1.0 - abs(e.x) - abs(e.y));
    let t = max(-n.z, 0.0);
    n.x += select(t, -t, n.x >= 0.0);
    n.y += select(t, -t, n.y >= 0.0);
    return normalize(n);
}

fn hash3(p: vec3u) -> f32 {
    var x = p.x * 1664525u + p.y * 22695477u + p.z * 2891336453u + 1013904223u;
    x ^= x >> 16u; x *= 2246822519u; x ^= x >> 13u; x *= 3266489917u; x ^= x >> 16u;
    return f32(x) / 4294967296.0;
}

// interleaved gradient noise (Jimenez 2014), animated by the frame index
fn ign(p: vec2f, frameIndex: f32) -> f32 {
    let q = p + 5.588238 * (frameIndex % 64.0);
    return fract(52.9829189 * fract(dot(q, vec2f(0.06711056, 0.00583715))));
}
