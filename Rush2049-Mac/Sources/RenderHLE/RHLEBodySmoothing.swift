// RenderHLE — rounded N64 car bodies (high quality only).
//
// A car body the game draws with its own model (CAR<n>FRAME1 level 0, and its environment-map shell CAR<n>SHEEN over it) is
// drawn as curved PN triangles (Vlachos, Peters, Boyd, Mitchell 2001): each triangle the game drew this frame becomes L x L
// sub-triangles on a cubic patch through its corners, bent by the corners' normals. Everything but the position is the game's:
// s, t, colour and fog of every sub-triangle vertex are interpolated linearly between the triangle's own three vertices, and the
// sub-triangles are drawn with the triangle's draw state, tiles and textures, so the paint, the decals and the SHEEN's
// environment-map coordinates (made by the game per vertex, each frame) land where the N64 puts them.
//
// The normals and which edges curve come from the whole body (one frame lacks the back faces the game culled):
// Resources/models/body_smoothing.json, written by tools/remaster/smooth_bodies.py. Per body: each position with its normals,
// one per smoothing group (faces joined across edges flatter than the crease angle), and the edges whose ends take the same
// normals from the faces on both sides. A corner takes the normal of its position nearest its face normal; only listed edges
// curve, every other edge is straight on both sides, so the two triangles of an edge always build the same curve: no cracks.
// The SHEEN shares its body's positions (tools/content/meshes) and is smoothed with the body's data, so it stays on the body.
// A triangle whose corners are not in the data (another level, a changed model) is drawn subdivided but flat.
//
// The game's triangles are found in model space through the call's matrix (world = v * MV; the vertices are s16, so model
// positions round to integers). The cars drawn so are an allowlist (the json's "allow", or RUSH_SMOOTH_CARS: "all", "none" or
// CAR<n> prefixes separated by commas), checked by review: the renderer smooths only those, only with high quality, and never a
// body the pack replaces with a model.

import Foundation
import Metal
import simd

public final class RHLEBodySmoothing {
    struct Body {
        var vertexIndex: [Int64: Int] = [:]      // packed integer model position -> vertex
        var normals: [[SIMD3<Float>]] = []       // per vertex: one normal per smoothing group
        var curvedEdges: Set<Int64> = []         // packed (lower vertex, higher vertex)
    }
    /// Bodies by car prefix ("CAR4").
    var bodies: [String: Body] = [:]
    /// The car prefixes drawn smoothed.
    public var allowed: Set<String> = []
    /// Segments per triangle edge (each triangle becomes level x level sub-triangles).
    public let level: Int
    public private(set) var loadError: String?
    /// Tessellated model positions per body and triangle (its three vertex indices in the game's order).
    var patchCache: [String: [SIMD3<Int32>: [SIMD3<Float>]]] = [:]
    /// Barycentric weights of the pattern's vertices (corner 0, 1, 2) and its triangles.
    let weights: [SIMD3<Float>]
    let pattern: [UInt32]
    var verticesPerTriangle: Int { weights.count }
    var indicesPerTriangle: Int { pattern.count }

    public init(resources: URL?, pack: URL?, level: Int = 4) {
        self.level = max(1, level)
        var w: [SIMD3<Float>] = []
        var row: [[Int]] = []
        for i in 0...self.level {                   // i steps toward corner 1, j toward corner 2
            var r: [Int] = []
            for j in 0...(self.level - i) {
                r.append(w.count)
                let v = Float(i) / Float(self.level), u = Float(j) / Float(self.level)
                w.append(SIMD3(1 - v - u, v, u))
            }
            row.append(r)
        }
        var p: [UInt32] = []
        for i in 0..<self.level {
            for j in 0..<(self.level - i) {
                p += [UInt32(row[i][j]), UInt32(row[i + 1][j]), UInt32(row[i][j + 1])]
                if j + 1 < self.level - i { p += [UInt32(row[i + 1][j]), UInt32(row[i + 1][j + 1]), UInt32(row[i][j + 1])] }
            }
        }
        weights = w
        pattern = p
        for base in [resources, pack] {           // the pack's file, when it has one, wins
            guard let url = base?.appendingPathComponent("models/body_smoothing.json"), FileManager.default.fileExists(atPath: url.path) else { continue }
            load(url)
        }
        if let e = ProcessInfo.processInfo.environment["RUSH_SMOOTH_CARS"] {
            allowed = e == "all" ? Set(bodies.keys) : e == "none" ? [] : Set(e.split(separator: ",").map(String.init))
        }
    }

    public var isEmpty: Bool { bodies.isEmpty || allowed.isEmpty }

    static func positionKey(_ x: Int32, _ y: Int32, _ z: Int32) -> Int64 {
        (Int64(x) & 0xFFFFF) << 40 | (Int64(y) & 0xFFFFF) << 20 | (Int64(z) & 0xFFFFF)
    }
    static func edgeKey(_ a: Int, _ b: Int) -> Int64 { Int64(min(a, b)) << 32 | Int64(max(a, b)) }

    func load(_ url: URL) {
        guard let data = try? Data(contentsOf: url),
              let doc = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { loadError = "unreadable \(url.path)"; return }
        bodies = [:]
        patchCache = [:]
        for b in doc["bodies"] as? [[String: Any]] ?? [] {
            guard let object = b["object"] as? String, let r = object.range(of: "FRAME1") else { continue }
            var body = Body()
            for (i, v) in (b["vertices"] as? [[Any]] ?? []).enumerated() {
                guard v.count == 2, let p = v[0] as? [NSNumber], p.count == 3, let ns = v[1] as? [[NSNumber]] else { continue }
                body.vertexIndex[RHLEBodySmoothing.positionKey(p[0].int32Value, p[1].int32Value, p[2].int32Value)] = i
                while body.normals.count < i { body.normals.append([]) }
                body.normals.append(ns.compactMap { $0.count == 3 ? SIMD3($0[0].floatValue, $0[1].floatValue, $0[2].floatValue) : nil })
            }
            for e in b["curved_edges"] as? [[NSNumber]] ?? [] where e.count == 2 {
                body.curvedEdges.insert(RHLEBodySmoothing.edgeKey(e[0].intValue, e[1].intValue))
            }
            bodies[String(object[..<r.lowerBound])] = body
        }
        allowed = Set((doc["allow"] as? [String]) ?? [])
    }

    /// The body prefix ("CAR4") of an object call drawn smoothed, or nil: CAR<n>FRAME1 or CAR<n>SHEEN at level 0, allowed, with data.
    func bodyPrefix(object name: String, lod: Int) -> String? {
        guard lod == 0, name.hasPrefix("CAR") else { return nil }
        let prefix: Substring
        if let r = name.range(of: "FRAME1"), r.upperBound == name.endIndex { prefix = name[..<r.lowerBound] }
        else if name.hasSuffix("SHEEN") { prefix = name.dropLast(5) }
        else { return nil }
        let p = String(prefix)
        return allowed.contains(p) && bodies[p] != nil ? p : nil
    }

    /// PN patch positions (model space) of one triangle at the pattern's weights. `n` the corner normals, `curved` per edge
    /// (0-1, 1-2, 2-0) whether it curves.
    func patch(_ p: [SIMD3<Float>], _ n: [SIMD3<Float>], _ curved: [Bool]) -> [SIMD3<Float>] {
        // edge control points: b_ij near corner i on edge i-j
        func control(_ i: Int, _ j: Int, _ edgeCurves: Bool) -> SIMD3<Float> {
            let straight = (2 * p[i] + p[j]) / 3
            return edgeCurves ? straight - simd_dot(p[j] - p[i], n[i]) * n[i] / 3 : straight
        }
        let b210 = control(0, 1, curved[0]), b120 = control(1, 0, curved[0])
        let b021 = control(1, 2, curved[1]), b012 = control(2, 1, curved[1])
        let b102 = control(2, 0, curved[2]), b201 = control(0, 2, curved[2])
        let e = (b210 + b120 + b021 + b012 + b102 + b201) / 6
        let v = (p[0] + p[1] + p[2]) / 3
        let b111 = e + (e - v) / 2
        return weights.map { w in
            let a = w.x, b = w.y, c = w.z
            let t1 = p[0] * (a * a * a) + p[1] * (b * b * b) + p[2] * (c * c * c)
            let t2 = 3 * (b210 * (a * a * b) + b120 * (a * b * b) + b201 * (a * a * c))
            let t3 = 3 * (b021 * (b * b * c) + b012 * (b * c * c) + b102 * (a * c * c))
            return t1 + t2 + t3 + 6 * b111 * (a * b * c)
        }
    }

    /// The tessellated model positions of a triangle the game drew with model positions `m` (rounded to the s16 grid).
    func positions(body prefix: String, model m: [SIMD3<Float>]) -> [SIMD3<Float>] {
        let r0 = SIMD3<Int32>(m[0].rounded(.toNearestOrAwayFromZero)), r1 = SIMD3<Int32>(m[1].rounded(.toNearestOrAwayFromZero)),
            r2 = SIMD3<Int32>(m[2].rounded(.toNearestOrAwayFromZero))
        let grid = [SIMD3<Float>(r0), SIMD3<Float>(r1), SIMD3<Float>(r2)]
        guard let body = bodies[prefix] else { return patch(grid, [], [false, false, false]) }
        let i0 = body.vertexIndex[RHLEBodySmoothing.positionKey(r0.x, r0.y, r0.z)]
        let i1 = body.vertexIndex[RHLEBodySmoothing.positionKey(r1.x, r1.y, r1.z)]
        let i2 = body.vertexIndex[RHLEBodySmoothing.positionKey(r2.x, r2.y, r2.z)]
        guard let i0 = i0, let i1 = i1, let i2 = i2 else {
            let face = simd_normalize(simd_cross(grid[1] - grid[0], grid[2] - grid[0]))
            return patch(grid, [face, face, face], [false, false, false])
        }
        let key = SIMD3<Int32>(Int32(i0), Int32(i1), Int32(i2))
        if let cached = patchCache[prefix]?[key] { return cached }
        let cross = simd_cross(grid[1] - grid[0], grid[2] - grid[0])
        let face = simd_length(cross) > 0 ? simd_normalize(cross) : SIMD3<Float>(0, 1, 0)
        let n = [i0, i1, i2].map { i -> SIMD3<Float> in
            body.normals[i].max(by: { simd_dot($0, face) < simd_dot($1, face) }) ?? face   // the group nearest the face
        }
        let curved = [(i0, i1), (i1, i2), (i2, i0)].map { body.curvedEdges.contains(RHLEBodySmoothing.edgeKey($0.0, $0.1)) }
        let out = patch(grid, n, curved)
        patchCache[prefix, default: [:]][key] = out
        return out
    }

    /// Append the sub-triangle vertices (RDLF layout, 40 bytes) of `count` triangles from vertex `first` of the frame, drawn by
    /// a call with model->world `mv` and model->framebuffer-clip `mvpf`. Returns the triangles written.
    func tessellate(body prefix: String, frame: RHLEFrame, first: Int, count: Int, mv: simd_float4x4, mvpf: simd_float4x4,
                    into out: inout [UInt8]) -> Int {
        let inverse = mv.inverse
        let stride = RHLEFrame.vertexStride
        let start = out.count
        let perTriangle = verticesPerTriangle
        out.append(contentsOf: repeatElement(0, count: count * perTriangle * stride))
        let w = weights
        frame.vertexData.withUnsafeBytes { (src: UnsafeRawBufferPointer) in
            out.withUnsafeMutableBytes { (dst: UnsafeMutableRawBufferPointer) in
                var o = start
                var model = [SIMD3<Float>](repeating: .zero, count: 3)
                for t in 0..<count {
                    var st0 = SIMD2<Float>(), st1 = SIMD2<Float>(), st2 = SIMD2<Float>()
                    var c0 = SIMD4<Float>(), c1 = SIMD4<Float>(), c2 = SIMD4<Float>()
                    for k in 0..<3 {
                        let v = (first + 3 * t + k) * stride
                        let m = inverse * SIMD4<Float>(src.loadUnaligned(fromByteOffset: v + 24, as: Float.self),
                                                       src.loadUnaligned(fromByteOffset: v + 28, as: Float.self),
                                                       src.loadUnaligned(fromByteOffset: v + 32, as: Float.self), 1)
                        model[k] = SIMD3(m.x, m.y, m.z)
                        let st = SIMD2<Float>(src.loadUnaligned(fromByteOffset: v + 16, as: Float.self),
                                              src.loadUnaligned(fromByteOffset: v + 20, as: Float.self))
                        let c = SIMD4<Float>(Float(src[v + 36]), Float(src[v + 37]), Float(src[v + 38]), Float(src[v + 39]))
                        switch k { case 0: st0 = st; c0 = c; case 1: st1 = st; c1 = c; default: st2 = st; c2 = c }
                    }
                    let positions = self.positions(body: prefix, model: model)
                    for q in 0..<perTriangle {
                        let p4 = SIMD4<Float>(positions[q], 1)
                        let clip = mvpf * p4, world = mv * p4
                        let b = w[q]
                        let st = b.x * st0 + b.y * st1 + b.z * st2
                        let c = simd_clamp(b.x * c0 + b.y * c1 + b.z * c2 + 0.5, SIMD4(repeating: 0), SIMD4(repeating: 255))
                        dst.storeBytes(of: clip, toByteOffset: o, as: SIMD4<Float>.self)   // pos (fb clip)
                        dst.storeBytes(of: st.x, toByteOffset: o + 16, as: Float.self)
                        dst.storeBytes(of: st.y, toByteOffset: o + 20, as: Float.self)
                        dst.storeBytes(of: world.x, toByteOffset: o + 24, as: Float.self)
                        dst.storeBytes(of: world.y, toByteOffset: o + 28, as: Float.self)
                        dst.storeBytes(of: world.z, toByteOffset: o + 32, as: Float.self)
                        dst.storeBytes(of: SIMD4<UInt8>(truncatingIfNeeded: SIMD4<Int32>(c.rounded(.down))), toByteOffset: o + 36, as: SIMD4<UInt8>.self)
                        o += stride
                    }
                }
            }
        }
        return count
    }
}
