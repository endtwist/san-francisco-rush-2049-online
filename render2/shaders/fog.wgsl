// render2/shaders/fog.wgsl — volumetric height fog in froxels (view-aligned cells: screen tiles x exponential depth slices).
// cs_fog_inject: each froxel's extinction (the height fog of the Blender stills: density falling linearly with height) and the light
// it scatters toward the eye: every punctual light of its cluster (Henyey-Greenstein phase), the moon (shadowed by its cascades)
// and the sky's mean radiance. cs_fog_integrate: front to back along each tile's ray, the scattered light and the transmittance
// reaching each slice's far edge (energy-conserving step integration, Hillaire 2015). The composite samples it at each pixel's depth.

@group(0) @binding(0) var<uniform> frame: Frame;

struct FogParams { near: f32, far: f32, slices: f32, pad: f32 };

fn fog_slice_depth(s: f32, p: FogParams) -> f32 {
    if (s <= 0.0) { return 0.0; }
    return p.near * pow(p.far / p.near, s / p.slices);
}

fn fog_extinction(y: f32) -> f32 {
    if (y < frame.fogBox.x || y > frame.fogBox.y) { return 0.0; }
    let t = clamp((y - frame.fog.z) / max(frame.fog.w - frame.fog.z, 1e-3), 0.0, 1.0);
    return mix(frame.fog.x, frame.fog.y, t) * frame.fogBox.w;
}

fn phase_hg(cosTheta: f32, g: f32) -> f32 {
    let g2 = g * g;
    return (1.0 - g2) / (4.0 * PI * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4), 1.5));
}
