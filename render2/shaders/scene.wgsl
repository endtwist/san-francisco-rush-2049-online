// render2/shaders/scene.wgsl — the scene's geometry passes: the moon's shadow cascades, the depth/normal/motion prepass and the
// forward PBR pass (after common.wgsl). One vertex layout (r2_gltf.h R2Vertex), one material layout (r2_scene.c).

struct Object {
    model: mat4x4f,
    prevModel: mat4x4f,
    paint: array<vec4f, 3>, // a car's three paint colours (sRGB-encoded rgb), 0 for the world
    lights: vec4f,          // a car's brake, head, boost lights 0..1
};

struct Material {
    baseColor: vec4f,
    emissive: vec4f,        // rgb radiance scale; w alpha cutoff
    params: vec4f,          // metallic, roughness, normal scale, occlusion strength
    flags: vec4u,           // alpha mode (0 opaque, 1 mask, 2 blend), lightmapped, road, shading (r2_gltf.h R2_SHADING_*: 1 car paint)
};

@group(0) @binding(0) var<uniform> frame: Frame;
@group(0) @binding(1) var<storage, read> lights: array<Light>;
@group(0) @binding(2) var<storage, read> clusterRanges: array<ClusterRange>;
@group(0) @binding(3) var<storage, read> clusterLights: array<u32>;
@group(0) @binding(4) var<storage, read> objects: array<Object>;
@group(0) @binding(5) var linearRepeat: sampler;
@group(0) @binding(6) var linearClamp: sampler;
@group(0) @binding(7) var shadowSampler: sampler_comparison;
@group(0) @binding(8) var shadowMap: texture_depth_2d_array;
@group(0) @binding(9) var lightmap: texture_2d<f32>;
@group(0) @binding(10) var brdfLut: texture_2d<f32>;
@group(0) @binding(11) var probes: texture_cube_array<f32>;
@group(0) @binding(12) var sky: texture_2d<f32>;
@group(0) @binding(13) var ambientOcclusion: texture_2d<f32>;
@group(0) @binding(14) var<storage, read> lightFaces: array<LightFace>;
@group(0) @binding(15) var lightShadowAtlas: texture_depth_2d;

@group(1) @binding(0) var<uniform> material: Material;
@group(1) @binding(1) var baseColorTexture: texture_2d<f32>;
@group(1) @binding(2) var metallicRoughnessTexture: texture_2d<f32>;
@group(1) @binding(3) var normalTexture: texture_2d<f32>;
@group(1) @binding(4) var emissiveTexture: texture_2d<f32>;
@group(1) @binding(5) var occlusionTexture: texture_2d<f32>;
@group(1) @binding(6) var paintTexture: texture_2d<f32>;   // a car's paint map: r, g, b the weights of its three paints

struct ShadowPass { viewProj: mat4x4f };   // a moon cascade's or a light face's
@group(2) @binding(0) var<uniform> shadowPass: ShadowPass;

struct VertexIn {
    @location(0) position: vec3f,
    @location(1) normal: vec3f,
    @location(2) tangent: vec4f,
    @location(3) uv0: vec2f,
    @location(4) uv1: vec2f,
    @builtin(instance_index) object: u32,
};

struct VertexOut {
    @builtin(position) clip: vec4f,
    @location(0) world: vec3f,
    @location(1) normal: vec3f,
    @location(2) tangent: vec4f,
    @location(3) uv0: vec2f,
    @location(4) uv1: vec2f,
    @location(5) current: vec4f,     // unjittered clip, this frame
    @location(6) previous: vec4f,    // unjittered clip, last frame
    @location(7) @interpolate(flat) object: u32,
};

@vertex
fn vs_scene(v: VertexIn) -> VertexOut {
    let o = objects[v.object];
    var out: VertexOut;
    var world = o.model * vec4f(v.position, 1.0);
    var prevWorld = o.prevModel * vec4f(v.position, 1.0);
    if ((material.flags.x & 2u) != 0u) {
        // a decal laid on another surface: a few millimetres toward the eye (more with distance), so it wins its depth test
        let toEye = frame.eye.xyz - world.xyz;
        let pull = normalize(toEye) * (0.004 + 0.0004 * length(toEye));
        world = vec4f(world.xyz + pull, 1.0);
        prevWorld = vec4f(prevWorld.xyz + pull, 1.0);
    }
    out.world = world.xyz;
    out.normal = normalize((o.model * vec4f(v.normal, 0.0)).xyz);
    out.tangent = vec4f(normalize((o.model * vec4f(v.tangent.xyz, 0.0)).xyz + vec3f(1e-6)), v.tangent.w);
    if (material.flags.w == 6u || (material.flags.x & 16u) != 0u) { out.tangent = v.tangent; }   // the game's track's shade, a model's COLOR_0: as they are
    out.uv0 = v.uv0;
    out.uv1 = v.uv1;
    out.clip = frame.viewProj * world;
    out.current = frame.unjitteredViewProj * world;
    out.previous = frame.prevViewProj * prevWorld;
    out.object = v.object;
    return out;
}

@vertex
fn vs_shadow(v: VertexIn) -> VertexOut {
    let o = objects[v.object];
    var out: VertexOut;
    let world = o.model * vec4f(v.position, 1.0);
    out.world = world.xyz;
    out.uv0 = v.uv0;
    out.clip = shadowPass.viewProj * world;
    out.object = v.object;
    return out;
}

fn alpha_test(uv: vec2f) {
    if ((material.flags.x & 1u) != 0u) {
        let a = textureSample(baseColorTexture, linearRepeat, uv).a * material.baseColor.a;
        if (a < material.emissive.w) { discard; }
    }
}

@fragment
fn fs_shadow(in: VertexOut) {
    alpha_test(in.uv0);
}

struct MaterialSample {
    base: vec4f,
    normal: vec3f,
    metallic: f32,
    roughness: f32,
    occlusion: f32,
    emission: vec3f,
};

fn sample_material(in: VertexOut, frontFacing: bool) -> MaterialSample {
    var m: MaterialSample;
    // the game's track: the tile's own wrap per axis (mirror, clamp) applied here, sampled with the unwrapped uv's derivatives
    var uvb = in.uv0;
    let wrapFlags = u32(in.uv1.x + 0.5);
    if (material.flags.w == 6u) {
        let m2 = vec2<bool>((wrapFlags & 1u) != 0u, (wrapFlags & 2u) != 0u);
        let c2 = vec2<bool>((wrapFlags & 4u) != 0u, (wrapFlags & 8u) != 0u);
        let mirrored = 1.0 - abs(fract(uvb * 0.5) * 2.0 - 1.0);
        uvb = select(uvb, mirrored, m2);
        uvb = select(uvb, clamp(uvb, vec2f(0.0), vec2f(1.0)), c2);
    }
    let base = textureSampleGrad(baseColorTexture, linearRepeat, uvb, dpdx(in.uv0), dpdy(in.uv0)) * material.baseColor;
    // (on TEXCOORD_1, the lightmap's layout: level 0, as the lightmap)
    var mr = textureSample(metallicRoughnessTexture, linearRepeat, in.uv0);
    if (material.flags.y == 2u) { mr = textureSampleLevel(metallicRoughnessTexture, linearClamp, in.uv1, 0.0); }
    // (x, y only: z rebuilt, so a two-channel BC5 normal map and an RGB one read alike)
    let nxy = textureSample(normalTexture, linearRepeat, in.uv0).xy * 2.0 - 1.0;
    let nt = vec3f(nxy, sqrt(max(1.0 - dot(nxy, nxy), 0.0)));
    let em = textureSample(emissiveTexture, linearRepeat, in.uv0).rgb;
    let occ = textureSample(occlusionTexture, linearRepeat, in.uv0).r;
    let paintWeights = textureSample(paintTexture, linearRepeat, in.uv0).rgb;
    // the texture's relief for the track's bump (screen-space derivatives of its luminance and of the position, taken here where the
    // control flow is uniform: Mikkelsen 2010, bump mapping unparametrized surfaces)
    let reliefH = dot(base.rgb, vec3f(0.3, 0.59, 0.11));
    let reliefDx = dpdx(reliefH);
    let reliefDy = dpdy(reliefH);
    let worldDx = dpdx(in.world);
    let worldDy = dpdy(in.world);
    if ((material.flags.x & 1u) != 0u && base.a < material.emissive.w) { discard; }
    // the world dissolves within 2 m of the eye: the game's camera goes where the N64 track had open space and the rebuilt street has
    // a tree, an awning or a wall (a dither the TAA resolves; the same in the prepass and the forward pass)
    if (in.object == 0u && frame.settings2.z < 0.5) {
        let near = distance(frame.eye.xyz, in.world);
        if (near < 2.0 && ign(in.clip.xy, frame.settings2.y) >= smoothstep(0.6, 2.0, near)) { discard; }
    }
    var n = normalize(in.normal);
    var t = in.tangent.xyz - n * dot(n, in.tangent.xyz);
    t = select(normalize(t), vec3f(0.0), dot(t, t) < 1e-10);
    if (!frontFacing) { n = -n; }
    let b = cross(n, t) * in.tangent.w * select(-1.0, 1.0, frontFacing);
    let ns = vec3f(nt.xy * material.params.z, nt.z);
    var mapped = normalize(t * ns.x + b * ns.y + n * max(ns.z, 1e-3));
    if (dot(t, t) < 0.5) { mapped = n; }
    m.normal = mapped;
    var albedo = base.rgb;
    var vertexColour = vec3f(1.0);
    if ((material.flags.x & 16u) != 0u) { vertexColour = pow(clamp(in.tangent.rgb, vec3f(0.0), vec3f(1.0)), vec3f(2.2)); }
    if (material.flags.w == 1u) {
        // the pack's repaint (references/remaster-car-models.md): fixed + w1 C1 + w2 C2 + w3 C3, in the texture's own (sRGB) encoding
        let o = objects[in.object];
        let encoded = pow(albedo, vec3f(1.0 / 2.2)) + paintWeights.r * o.paint[0].rgb + paintWeights.g * o.paint[1].rgb + paintWeights.b * o.paint[2].rgb;
        albedo = pow(clamp(encoded, vec3f(0.0), vec3f(1.0)), vec3f(2.2));
        // the game's combiner tint of the body's draws (paint[k].w: r, g, b) is the game's light at the car (0.39 grey in the dark,
        // 0.67 0.50 0.32 under the sodium lamps): render2's own lights light the albedo; the tint colours the cars' fill (below)
    }
    {
        albedo *= vertexColour;   // the model's COLOR_0 (the game's shade per vertex on the pack's bodies), as the look multiplies it
    }
    m.base = vec4f(albedo, base.a);
    m.metallic = clamp(mr.b * material.params.x, 0.0, 1.0);
    m.roughness = clamp(mr.g * material.params.y, 0.03, 1.0);
    m.occlusion = mix(1.0, occ, material.params.w);
    m.emission = em * material.emissive.rgb * frame.settings.z;
    let shading = material.flags.w;
    if (shading == 6u) {
        // the game's track: the texel times the game's baked shade (sRGB-encoded) is its colour, and its own light (track_light)
        let shade = pow(clamp(in.tangent.rgb, vec3f(0.0), vec3f(1.0)), vec3f(2.2));
        m.base = vec4f(m.base.rgb * shade, m.base.a * clamp(in.tangent.a, 0.0, 1.0));   // the shade's alpha: a fireball's, a puff's fade
        m.metallic = 0.0;
        // wet road (params.x: road_wet): the road damp, a level surface whose texel is grey and darkish (kerb, pavement; not grass, not
        // the chequer's white) only a little: see below
        // the surface class (uv1.y, the GL look's hle_material.c from the game's own texels): 1 road, 2 + 15 x strength emissive
        let packedCls = u32(in.uv1.y + 0.5);
        let cls = packedCls & 31u;
        let level = f32((packedCls >> 5u) & 15u) / 15.0;   // the texture's mean brightness
        let foliage = ((packedCls >> 9u) & 1u) != 0u;
        let mx = max(base.r, max(base.g, base.b));
        let sat = (mx - min(base.r, min(base.g, base.b))) / max(mx, 1e-3);
        let asphaltish = (1.0 - smoothstep(0.12, 0.3, sat)) * (1.0 - smoothstep(0.45, 0.7, mx)) * 0.6;
        // the road (class 1) damp asphalt: its roughness down to 0.25 at most, so the lights smear into streaks rather than mirroring the
        // scenery, a faint grain from the texture's luminance; any other level ground (sidewalks, kerbs, plazas) only damp: a little darker,
        // rough (0.6 at most), no relief
        let isRoad = cls == 1u;
        let wet = material.params.x * smoothstep(0.8, 0.95, abs(n.y)) * select(asphaltish, 1.0, isRoad);
        m.roughness = select(mix(0.9, 0.6, wet), mix(0.9, 0.35, wet), isRoad);
        m.base = vec4f(m.base.rgb * (1.0 - select(0.15, 0.2, isRoad) * wet), m.base.a);
        m.emission = m.base.rgb * material.emissive.rgb;
        if (isRoad) {
            let r1 = cross(worldDy, n);
            let r2 = cross(n, worldDx);
            let det = dot(worldDx, r1);
            let grad = sign(det) * (reliefDx * r1 + reliefDy * r2);
            let strength = 0.06 * (0.3 + 0.7 * wet);
            let bumped = normalize(abs(det) * n - grad * strength);
            m.normal = select(m.normal, bumped, abs(det) > 1e-12);
        }
        // a lamp in a dark texture (a street lamp's head, its lit band): the texture's few brightest texels glow (not on the ground:
        // a road's white lines stay paint)
        let hot = smoothstep(0.78, 0.95, mx) * (1.0 - smoothstep(0.4, 0.5, level)) * (1.0 - smoothstep(0.6, 0.8, n.y));   // (n faces the eye: the ground's is up, a lamp head's underside down)
        m.emission += base.rgb * pow(base.rgb / max(mx, 1e-3), vec3f(2.0)) * hot * material.params.w * 1.5;
        // foliage (the game's tree cards and forest walls): light through the leaves from the moon and the sky, a little brighter
        if (foliage) {
            let L = frame.moonDirection.xyz;
            let through = 0.35 + 0.65 * max(dot(-n, L), 0.0);
            m.emission += m.base.rgb * (frame.moonIrradiance.rgb * through * 0.8 + frame.skyAmbient.rgb * 2.0);
            m.roughness = 0.75;
        }
        if (cls >= 2u) {
            // emissive (lit windows, signs, neon): its bright texels give their own light, lifted into HDR for the bloom
            let glow = f32(cls - 2u) / 15.0;
            // (its colour saturated once more: the tone map's highlights desaturate, the game's lights are coloured)
            m.emission += base.rgb * pow(base.rgb / max(mx, 1e-3), vec3f(2.0)) * smoothstep(0.25, 0.8, mx) * glow * material.params.w;
        }
    }
    if (shading == 5u) {
        // the start line's chequer, Blender's checker colours (linear)
        let cell = vec2i(floor(in.uv0 * 4.0));   // the N64 start line's squares (8 texels: the uv is texels / 32)
        let odd = ((cell.x + cell.y) & 1) != 0;
        m.base = vec4f(select(vec3f(0.75, 0.75, 0.72), vec3f(0.03), odd), 1.0);
    }
    var fillShape = 1.0;   // the cars' fill over a tyre's round: its rubber lit from above, as the original shades it (below)
    if (shading == 2u) {
        // a game wheel (its N64 texels): the bright texels are the rim's metal, the dark ones the tyre's rubber
        let l = luminance(m.base.rgb);
        let metal = smoothstep(0.12, 0.35, l);
        m.metallic = metal;
        m.roughness = mix(0.85, 0.32, metal);
        let rubber = 1.0 - metal;
        // rubber: its albedo a tyre's (2.5 %: the N64 texels are near black, below any real rubber), a soft sheen (rough 0.6, not 0.85: the
        // street lamps and headlights draw its round sidewall and tread as the original's shading does); it takes the cars' fill below with
        // the game's light at its car (r2_passes.c: a part takes its car's tint), so the tyres read as dark rubber where the game's do
        let tyre = max(m.base.rgb, vec3f(0.025));
        m.base = vec4f(mix(m.base.rgb, tyre, rubber), m.base.a);
        m.roughness = mix(m.roughness, 0.6, rubber);
        // the fill on the rubber shaped by its normal (the tread on top and the upper sidewall lit, the underside dark): a round tyre, not
        // a flat grey disc
        let up = clamp(0.5 + 0.5 * m.normal.y, 0.0, 1.0);
        fillShape = mix(1.0, 0.35 + 1.15 * up * up, rubber);
    } else if (shading == 3u) {
        // a car's light card: its object's colour and emission (r2_cars.c)
        let o = objects[in.object];
        m.base = vec4f(vec3f(0.02), 1.0);
        m.roughness = 0.2;
        m.emission = o.paint[0].rgb * o.lights.x;
    } else if (shading == 4u) {
        // a car body's tail lights: running at night (the headlights' state), bright with the brake
        let o = objects[in.object];
        let glow = 0.3 * o.lights.y + 6.0 * o.lights.x;   // running dim (the look's tail lights are small red spots), bright on the brake
        m.emission += vec3f(1.0, 0.04, 0.02) * glow * max(luminance(m.base.rgb), 0.15) * 2.0;
    }
    // the cars (bodies and their parts, not the light cards): a fill of their own colour, as the game's look lights them (after
    // the wheels' rubber above: the fill lights the tyre's rubber, not its near-black texel)
    if (in.object >= 1u && f32(in.object) < frame.cars.y && shading != 3u) {
        let o = objects[in.object];
        let tint = select(vec3f(1.0), vec3f(o.paint[0].w, o.paint[1].w, o.paint[2].w), o.paint[0].w + o.paint[1].w + o.paint[2].w > 0.0);
        m.emission += m.base.rgb * tint * frame.cars.x * fillShape;
    }
    // the wet road (a global wetness, 0 in the Blender stills: their roads are wet by their own roughness maps): darker, glossier
    let wet = frame.settings2.w * f32(material.flags.z);
    // (damp, not a black mirror: the asphalt's grey and its texture read through; the lights smear into streaks)
    m.base = vec4f(m.base.rgb * mix(1.0, 0.85, wet), m.base.a);
    m.roughness = mix(m.roughness, 0.3, wet * 0.6);
    return m;
}

// ---------------------------------------------------------------- prepass: depth, normal + roughness, motion

struct PrepassOut {
    @location(0) normalRoughness: vec4f,
    @location(1) motion: vec4f,
};

@fragment
fn fs_prepass(in: VertexOut, @builtin(front_facing) frontFacing: bool) -> PrepassOut {
    let m = sample_material(in, frontFacing);
    var out: PrepassOut;
    out.normalRoughness = vec4f(m.normal, m.roughness);
    let cur = in.current.xy / in.current.w;
    let prev = in.previous.xy / in.previous.w;
    out.motion = vec4f((cur - prev) * vec2f(0.5, -0.5), f32(material.flags.w), 0.0);   // uv units: current - previous
    return out;
}

// ---------------------------------------------------------------- forward

fn moon_shadow(world: vec3f, normal: vec3f, viewDepth: f32) -> f32 {
    let count = u32(frame.cascadeSplits.w);
    var c = 0u;
    loop {
        if (c + 1u >= count || viewDepth < frame.cascadeSplits[c]) { break; }
        c += 1u;
    }
    let p = frame.cascade[c] * vec4f(world + normal * (0.05 + 0.05 * f32(c)), 1.0);
    let uv = p.xy * vec2f(0.5, -0.5) + 0.5;
    if (any(uv < vec2f(0.0)) || any(uv > vec2f(1.0)) || p.z > 1.0) { return 1.0; }
    let texel = 1.0 / f32(textureDimensions(shadowMap).x);
    var sum = 0.0;
    for (var y = -1; y <= 1; y++) {
        for (var x = -1; x <= 1; x++) {
            sum += textureSampleCompareLevel(shadowMap, shadowSampler, uv + vec2f(f32(x), f32(y)) * texel * 1.5, i32(c), p.z - 0.0015);
        }
    }
    return sum / 9.0;
}

fn decode_lightmap(uv: vec2f) -> vec3f {
    // (level 0: a lightmap's islands lie a few texels apart; its mips at a grazing road blend neighbouring islands into stripes)
    let e = textureSampleLevel(lightmap, linearClamp, uv, 0.0);
    return e.rgb * e.a * 16.0;    // RGBM, range 16 (tools/rebuild/export_v2.py)
}

// the probes' radiance along r at a roughness's mip; blended by distance to each probe's centre
fn probe_radiance(p: vec3f, r: vec3f, roughness: f32) -> vec3f {
    let count = u32(frame.probeInfo.x);
    let levels = f32(textureNumLevels(probes));
    let lod = roughness * (levels - 1.0);
    var sum = vec3f(0.0);
    var weight = 0.0;
    for (var i = 0u; i < count; i++) {
        let pr = frame.probes[i];
        let d = distance(p, pr.xyz);
        let w = clamp(1.0 - d / pr.w, 0.0, 1.0);
        if (w <= 0.0) { continue; }
        let ww = w * w + 1e-4;
        sum += textureSampleLevel(probes, linearClamp, r, i, lod).rgb * ww;
        weight += ww;
    }
    if (weight <= 0.0) {
        // outside every probe: the sky
        return textureSampleLevel(sky, linearClamp, equirect_uv(r), 4.0 + roughness * 4.0).rgb * frame.skyAmbient.w;
    }
    return sum / weight;
}

struct ForwardOut {
    @location(0) color: vec4f,       // HDR radiance (everything but the environment's specular)
    @location(1) specular: vec4f,    // the environment specular's weight (rgb) and roughness (a): the reflections pass adds it
};

// the tyres' contact shadows at a world point on the ground: 1 open, less under a tyre (a soft ellipse along the tyre, darkest at its
// patch, gone 12 cm above or below the ground it was laid on)
fn contact_occlusion(p: vec3f) -> f32 {
    var open = 1.0;
    let n = u32(frame.contactInfo.x);
    for (var i = 0u; i < n; i++) {
        let a = frame.contacts[2u * i];
        let b = frame.contacts[2u * i + 1u];
        let d = p - a.xyz;
        let along = (d.x * b.x + d.z * b.y) / b.z;
        let across = (d.x * b.y - d.z * b.x) / b.w;
        let q = along * along + across * across;
        if (q >= 1.0) { continue; }
        let fall = 1.0 - smoothstep(0.0, 1.0, sqrt(q));
        let level = 1.0 - smoothstep(0.04, 0.12, abs(d.y));
        open *= 1.0 - frame.contactInfo.y * a.w * fall * fall * level;
    }
    return open;
}

@fragment
fn fs_forward(in: VertexOut, @builtin(front_facing) frontFacing: bool) -> ForwardOut {
    let m = sample_material(in, frontFacing);
    var s: Surface;
    s.position = in.world;
    s.normal = m.normal;
    s.view = normalize(frame.eye.xyz - in.world);
    s.albedo = m.base.rgb * (1.0 - m.metallic);
    s.f0 = mix(vec3f(0.04), m.base.rgb, m.metallic);
    s.roughness = m.roughness;
    let capture = frame.settings2.z > 0.5;
    let viewPos = frame.view * vec4f(in.world, 1.0);
    let viewDepth = -viewPos.z;

    // a baked surface (the lightmap holds its diffuse light, direct and bounced: tools/rebuild/oneframe_bake.py): the punctual lights and
    // the moon add their specular only (the lamps' glints on the wet road, the rails); its albedo goes to the lightmap's term below
    let baked = material.flags.y >= 1u && frame.settings.y > 0.0;
    let bakedAlbedo = s.albedo;
    if (baked) { s.albedo = vec3f(0.0); }

    // punctual lights: this cluster's (a probe capture has no clusters: every light)
    var direct = vec3f(0.0);
    var lightCount = 0u;
    if (capture) {
        let n = frame.clusterGrid.w;
        for (var i = 0u; i < n; i++) { direct += shade_light(s, lights[i]) * light_shadow(i, in.world, in.normal); }
        lightCount = n;
    } else {
        let range = clusterRanges[cluster_index(in.clip.xy, viewDepth)];
        for (var i = 0u; i < range.count; i++) {
            let index = clusterLights[range.offset + i];
            direct += shade_light(s, lights[index]) * light_shadow(index, in.world, select(-in.normal, in.normal, frontFacing));
        }
        lightCount = range.count;
    }
    // car paint: a clear coat over the base (a second, sharp GGX lobe from every light of the cluster)
    if (material.flags.w == 1u && !capture) {
        let range = clusterRanges[cluster_index(in.clip.xy, viewDepth)];
        var coat: Surface = s;
        coat.albedo = vec3f(0.0);
        coat.f0 = vec3f(0.04);
        coat.roughness = 0.06;
        for (var i = 0u; i < range.count; i++) {
            let index = clusterLights[range.offset + i];
            direct += shade_light(coat, lights[index]) * 0.5;
        }
    }
    // the moon
    if (frame.moonDirection.w > 0.0) {
        let ld = frame.moonDirection.xyz;
        let nl = dot(s.normal, ld);
        if (nl > 0.0) {
            let h = normalize(ld + s.view);
            let a = max(s.roughness * s.roughness, 0.002);
            let nv = max(dot(s.normal, s.view), 1e-4);
            let spec = d_ggx(max(dot(s.normal, h), 0.0), a) * v_smith(nv, nl, a) * f_schlick(s.f0, max(dot(s.view, h), 0.0));
            direct += frame.moonIrradiance.rgb * nl * (s.albedo / PI + spec) * moon_shadow(in.world, in.normal, viewDepth);
        }
    }

    // ambient occlusion: screen-space (not in a capture) times the material's own
    var ao = m.occlusion;
    if (!capture) { ao *= textureSampleLevel(ambientOcclusion, linearClamp, in.clip.xy * frame.screen.zw, 0.0).r; }
    // the tyres' contact shadows on the ground (the world, the game's track: object 0), on the light that reaches it too
    var contact = 1.0;
    if (in.object == 0u && !capture) { contact = contact_occlusion(in.world); }
    ao *= contact;
    direct *= contact;

    // indirect diffuse: the baked GI where the material has it, else the probes' most blurred level
    var indirect: vec3f;
    if (baked) {
        s.albedo = bakedAlbedo;
        indirect = decode_lightmap(in.uv1) * frame.settings.y;
    } else if (capture || frame.probeInfo.x < 0.5) {
        indirect = frame.skyAmbient.rgb * (0.5 + 0.5 * s.normal.y) * PI;
    } else {
        indirect = probe_radiance(in.world, s.normal, 1.0) * frame.probeInfo.z * PI;
    }
    // the street's fill (street_fill, W/m2): a floor under the world's indirect light (not the cars': they have their own) -- what a
    // night street gets from what the scene does not model (the city's windows, signs and lamps beyond the stretch). The baked light
    // holds only the stretch's own lamps, so away from them the road was black (1-9 / 255 under the AgX look, the original 30-60). Where
    // the bake is already brighter (the lamps' pools, v2b's own frame) it adds nothing: the pools keep their light, the dark between
    // them comes up to the floor. Warm white, a little more from above.
    // (not on the game's own track around the stretch either: its baked shade is the original's light, readable as it is)
    if (in.object == 0u && frame.cars.z > 0.0 && (material.flags.x & 32u) == 0u && material.flags.w != 6u) {
        let fill = vec3f(1.0, 0.86, 0.72) * frame.cars.z * (0.6 + 0.4 * max(s.normal.y, 0.0));
        let short = max(1.0 - luminance(indirect) / max(luminance(fill), 1e-4), 0.0);
        indirect += fill * short * short;
    }
    let diffuseIndirect = s.albedo / PI * indirect * ao;

    // the environment's specular weight (split sum): the reflections pass multiplies its radiance by it
    let nv = max(dot(s.normal, s.view), 1e-4);
    let dfg = textureSampleLevel(brdfLut, linearClamp, vec2f(nv, s.roughness), 0.0).rg;
    let specOcclusion = clamp(pow(nv + ao, exp2(-16.0 * s.roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
    var specWeight = (s.f0 * dfg.x + dfg.y) * specOcclusion * frame.probeInfo.y;
    if ((material.flags.x & 1u) != 0u && m.metallic > 0.5) {
        // an alpha-tested metal (the chain link's wire): its reflection of the surroundings kept to what it was approved with (the
        // probes' blue night sky on every strand turned the fence into a bright blue grid close up)
        specWeight *= 0.12;
    }
    if (material.flags.w == 1u) {
        // car paint: the environment's reflection kept to the game's look's (its cars reflect a dim cube of the N64 street; the rebuilt
        // street's probes at the chase camera's grazing angle mirrored silver over the paint): the base lobe at a third, the coat at a tenth
        specWeight = specWeight * 0.35 + vec3f(0.04 + 0.96 * pow(1.0 - nv, 5.0)) * specOcclusion * 0.1;
    }   // the clear coat's reflection (a third: at the chase camera's grazing angle a full coat mirrored the sky white over the paint)

    var color = direct + diffuseIndirect + m.emission;
    if (capture) {
        // no reflections pass in a capture: the sky in the reflection direction
        let r = reflect(-s.view, s.normal);
        color += specWeight * textureSampleLevel(sky, linearClamp, equirect_uv(r), s.roughness * 6.0).rgb * frame.skyAmbient.w;
    }

    // debug views
    let dv = u32(frame.settings.w);
    if (dv == 1u) { color = m.base.rgb; }
    else if (dv == 2u) { color = m.normal * 0.5 + 0.5; }
    else if (dv == 3u) { color = vec3f(m.roughness); }
    else if (dv == 4u) { color = direct; }
    else if (dv == 5u) { color = diffuseIndirect; }
    else if (dv == 7u) { color = vec3f(ao); }
    else if (dv == 9u) { color = vec3f(f32(lightCount) / 32.0, f32(lightCount) / 128.0, 0.0); }

    var out: ForwardOut;
    out.color = vec4f(color, select(1.0, m.base.a, (material.flags.x & 8u) != 0u));   // blended: the texel's alpha
    out.specular = vec4f(specWeight, m.roughness);
    return out;
}
