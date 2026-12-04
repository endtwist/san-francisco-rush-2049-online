// render2/shaders/light_shadow.wgsl — (in a module declaring `lights`, `lightFaces`, `lightShadowAtlas`, `shadowSampler`) the punctual
// lights' baked shadows: the static world's depth from each light, one 90-degree face per cube direction it shines into, in tiles
// of one atlas (r2_light_shadows.c). The faces a spot does not reach have no tile (its cone gives no light there anyway).

struct LightFace { viewProj: mat4x4f, tile: vec4f };   // tile: x, y (tiles), tile size / atlas size, -1 in x: none

fn light_shadow(index: u32, p: vec3f, n: vec3f) -> f32 {
    let l = lights[index];
    if (l.pad0 < 0.5) { return 1.0; }
    let d = p - l.position;
    let a = abs(d);
    var face = 0u;
    if (a.x >= a.y && a.x >= a.z) { face = select(1u, 0u, d.x > 0.0); }
    else if (a.y >= a.z) { face = select(3u, 2u, d.y > 0.0); }
    else { face = select(5u, 4u, d.z > 0.0); }
    let f = lightFaces[index * 6u + face];
    if (f.tile.x < 0.0) { return 1.0; }
    let dist = length(d);
    let q = f.viewProj * vec4f(p + n * (0.03 + 0.012 * dist), 1.0);
    let ndc = q.xyz / q.w;
    let tileSize = f32(textureDimensions(lightShadowAtlas).x) * f.tile.z;
    let edge = 1.0 / tileSize;
    let uv = clamp(ndc.xy * vec2f(0.5, -0.5) + 0.5, vec2f(edge), vec2f(1.0 - edge));
    let atlasUv = (f.tile.xy + uv) * f.tile.z;
    return textureSampleCompareLevel(lightShadowAtlas, shadowSampler, atlasUv, ndc.z - 0.0005);
}
