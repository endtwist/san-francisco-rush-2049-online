// tools/remaster/test/smoothing/main.swift: the rounded car bodies (Rush2049-Mac/Sources/RenderHLE/RHLEBodySmoothing.swift) and the
// game-textured round wheel (RHLEModels.swift extras.rhle_n64_tile) on the shipped resources.
// Built and run by tools/remaster/test_smoothing.sh. Arguments: the resources folder (Rush2049-Mac/Resources).
import Foundation
import Metal
import simd

var failures = 0
func check(_ ok: Bool, _ what: String) {
    print((ok ? "PASS " : "FAIL ") + what)
    if !ok { failures += 1 }
}

let resources = URL(fileURLWithPath: CommandLine.arguments[1])
let smoothing = RHLEBodySmoothing(resources: resources, pack: nil)
check(smoothing.bodies.count == 13, "body data for the 13 cars")
check(smoothing.verticesPerTriangle == 15 && smoothing.indicesPerTriangle == 48, "level 4: 15 vertices and 16 sub-triangles per triangle")
check(smoothing.bodyPrefix(object: "CAR12FRAME1", lod: 0) == (smoothing.allowed.contains("CAR12") ? "CAR12" : nil), "an allowed body is smoothed")
check(smoothing.bodyPrefix(object: "CAR12FRAME1", lod: 1) == nil, "level 1 keeps the game's triangles")
check(smoothing.bodyPrefix(object: "WHEELWHEEL1_LOD", lod: 0) == nil, "only car bodies")
check(smoothing.bodyPrefix(object: "CAR12HOOD", lod: 0) == nil, "only FRAME1 and SHEEN")

// a flat triangle (all corners on one plane, straight edges or normals along the plane's normal) stays flat
let flat = smoothing.patch([SIMD3(0, 0, 0), SIMD3(10, 0, 0), SIMD3(0, 0, 10)], Array(repeating: SIMD3<Float>(0, 1, 0), count: 3), [true, true, true])
check(flat.allSatisfy { abs($0.y) < 1e-5 }, "a flat panel stays flat")
// a curved edge: both triangles that share it (each in its own order) put the same points on it
let p = [SIMD3<Float>(0, 0, 0), SIMD3(10, 2, 0), SIMD3(5, 0, 8), SIMD3(5, 1, -8)]
let n = [simd_normalize(SIMD3<Float>(-0.3, 1, 0)), simd_normalize(SIMD3<Float>(0.4, 1, 0.1)), SIMD3<Float>(0, 1, 0.2), SIMD3<Float>(0, 1, -0.2)]
let a = smoothing.patch([p[0], p[1], p[2]], [n[0], n[1], n[2]], [true, true, true])
let b = smoothing.patch([p[1], p[0], p[3]], [n[1], n[0], n[3]], [true, true, true])
let lv = smoothing.level
func edge01(_ pts: [SIMD3<Float>]) -> [SIMD3<Float>] {          // pattern vertices with no corner-2 weight, from corner 0 to corner 1
    zip(smoothing.weights, pts).filter { $0.0.z == 0 }.sorted { $0.0.y < $1.0.y }.map { $0.1 }
}
let ea = edge01(a), eb = Array(edge01(b).reversed())
check(ea.count == lv + 1 && zip(ea, eb).allSatisfy { simd_distance($0, $1) < 1e-4 }, "a shared curved edge matches on both sides (no crack)")
check(ea[lv / 2].y > 1 + 1e-3 || ea[lv / 2].y < 1 - 1e-3, "a curved edge leaves its chord")
// the corners stay where the game puts them
check(simd_distance(a[0], p[0]) < 1e-5 && simd_distance(a[smoothing.weights.firstIndex { $0.y == 1 }!], p[1]) < 1e-5, "corners stay put")

// every body: on each triangle of the data's positions, each curved edge is listed with both ends known
for (prefix, body) in smoothing.bodies {
    let bad = body.curvedEdges.filter { Int($0 >> 32) >= body.normals.count || Int($0 & 0xFFFFFFFF) >= body.normals.count }
    check(bad.isEmpty && body.normals.allSatisfy { !$0.isEmpty }, "\(prefix): edges index known vertices, every vertex has a normal")
}

// the round wheel: game-textured, high quality only
if let device = MTLCreateSystemDefaultDevice() {
    let wheel = try RHLEModelLibrary.loadGLB(url: resources.appendingPathComponent("models/WHEELWHEEL1_LOD_LOD0.glb"), device: device, name: "WHEELWHEEL1_LOD")
    check(wheel.highQualityOnly, "the round wheel is high quality only")
    check(wheel.primitives.map { $0.n64Tile } == [0, 2], "hubcap on tile 0, tread on tile 2 (the game's textures)")
    check(wheel.primitives.allSatisfy { $0.texture == nil }, "no texture of its own")
}
print(failures == 0 ? "smoothing: all passed" : "smoothing: \(failures) failed")
exit(failures == 0 ? 0 : 1)
