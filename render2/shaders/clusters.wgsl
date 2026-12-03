// render2/shaders/clusters.wgsl — (after a module's `frame` declaration) a fragment's or froxel's light cluster

fn view_depth_to_slice(depth: f32) -> u32 {
    let s = log(max(depth, frame.clusterDepth.x)) * frame.clusterDepth.z + frame.clusterDepth.w;
    return u32(clamp(s, 0.0, f32(frame.clusterGrid.z) - 1.0));
}

fn cluster_index(fragXY: vec2f, viewDepth: f32) -> u32 {
    let tile = vec2u(clamp(fragXY * frame.screen.zw * vec2f(frame.clusterGrid.xy), vec2f(0.0), vec2f(frame.clusterGrid.xy) - 1.0));
    let z = view_depth_to_slice(viewDepth);
    return (z * frame.clusterGrid.y + tile.y) * frame.clusterGrid.x + tile.x;
}
