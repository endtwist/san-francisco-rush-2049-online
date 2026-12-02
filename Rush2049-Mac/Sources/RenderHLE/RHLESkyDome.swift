// RenderHLE — the round sky (high quality; NOT the N64's look).
//
// Every venue's sky (SKYSKY; references/tracks-and-roads.md "Sky") is a low-poly surface of revolution about a vertical
// axis: on track 1 a 10-sided prism (radius 28,800, one 64 x 32 texture per 36-degree panel), a cone-frustum band above it
// and a cone lid. Each panel is flat, so the picture bends at every corner: a horizontal line of the art (the horizon, the
// skyline, a cloud band) runs straight across a panel and turns where the next one starts, and the sky's bottom edge is a
// polyline. The game draws the sky following the eye horizontally (model-view (local / 16 + (camera.x, 0, camera.z)) times
// the camera); the draw list's world positions are camera-relative. The axis is the centre of the sky's rings: the circle
// through the sky's vertices at one height (tracks 4 and 6 have theirs about 700-900 units off the model's origin, and the
// lids' centres another 1,000 off the rings' axis). It is fitted from the frame's visible vertices and kept in the model's
// own space (RHLESkyAxis), so a frame that shows too little of a ring to fit one uses the last venue's fit.
//
// With high quality the sky's triangles are drawn on the surface of revolution they approximate. Each triangle is cut
// along the lines of constant angle every `sliceDegrees` (absolute angles about the axis), and the pieces' new corners are
// the points where those lines cross the triangle's edges, put on the surface: a point a fraction u along edge (a, b) in
// angle has the edge's height, radius, texture coordinates and colour at u, and lies at its exact angle. So
//  - s runs evenly with the angle along every edge (a panorama) instead of along the chord, t with the height;
//  - a panel's side is a straight line on the surface (a cylinder's or cone's generator), so cutting in angle alone is
//    exact, and a lid triangle with a corner on the axis is a fan from that corner;
//  - an edge point depends only on the edge's two vertices (taken in a fixed order) and the line's angle, so two triangles
//    sharing an edge make bit-identical points on it: no cracks;
//  - the game's own vertices stay as they are: the art keeps its corners where the game put them, and every line of the
//    picture runs round between them.
// A triangle that is not a panel of a surface of revolution (90 degrees of angle or more, two corners near the axis) is
// drawn as it is. The sky draws keep their state, combiner and textures; only their vertices change.

import Foundation
import simd

struct RHLESkyDome {
    /// The round sky's vertices (RDLF vertex records), to be appended after the frame's own.
    private(set) var vertexData = Data()
    /// Per sky draw (index into frame.draws): its vertices in vertexData, by panel (RHLESkySpan.first relative to vertexData).
    private(set) var spans: [Int: [RHLESkySpan]] = [:]
    /// The game's sky triangles, and its panels: the triangles of one draw, texture and angle range (a wall or band quad).
    private(set) var triangles: [RHLESkyTriangle] = []
    private(set) var panels: [[Int]] = []
    /// The angle between two cutting lines, in degrees (a divisor of 360).
    static let sliceDegrees = 2
    static let lineCount = 360 / sliceDegrees
    /// cos / sin of every cutting line's angle (the same values for every triangle).
    static let lineDirections: [SIMD2<Float>] = (0..<lineCount).map { k in
        let a = Double(k * sliceDegrees) * .pi / 180
        return SIMD2(Float(cos(a)), Float(sin(a)))
    }

    /// The sky's object calls (one per view): the calls of an object named ...SKYSKY (SKYSKY, STUNTSKYSKY).
    static func skyCalls(_ f: RHLEFrame) -> [Int] {
        f.calls.indices.filter { i in
            let c = f.calls[i]
            return c.objectIndex >= 0 && c.objectIndex < f.objects.count && f.objects[c.objectIndex].name.hasSuffix("SKYSKY")
        }
    }

    /// nil when the frame has no sky. A call whose projection does not reproduce its vertices' positions is left flat.
    ///
    /// `vertices` are the ones drawn: the frame's own, or between two built frames (the draw-time interpolation) their blend,
    /// re-transformed with blended matrices that the frame's calls do not hold, and not all with the same ones. The surface is built
    /// from the frame's own vertices and projection (always consistent), and every vertex it makes is moved as its sources are moved
    /// (RHLESkyVertex.shift): a corner by its own shift, a cut point by its edge's ends' shifts at its fraction along the edge. Without
    /// this the test of the projection failed on every blended frame, which then drew the flat panels: the sky changed shape from one
    /// displayed frame to the next.
    init?(frame f: RHLEFrame, vertices: Data, axis known: RHLESkyAxis) {
        let recordSize = RHLEFrame.vertexStride
        guard vertices.count >= f.vertexCount * recordSize, f.vertexData.count >= f.vertexCount * recordSize else { return nil }
        var out = Data()
        f.vertexData.withUnsafeBytes { (ownRaw: UnsafeRawBufferPointer) in
        vertices.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            func vertex(_ i: Int) -> RHLESkyVertex {
                let p = ownRaw.baseAddress!.advanced(by: i * recordSize)
                let fl = p.assumingMemoryBound(to: Float.self)
                let sh = raw.baseAddress!.advanced(by: i * recordSize).assumingMemoryBound(to: Float.self)
                func byte(_ o: Int) -> Float { Float(p.load(fromByteOffset: o, as: UInt8.self)) }
                return RHLESkyVertex(pos: SIMD4(fl[0], fl[1], fl[2], fl[3]), st: SIMD2(fl[4], fl[5]), world: SIMD3(fl[6], fl[7], fl[8]),
                                     rgba: SIMD4(byte(36), byte(37), byte(38), byte(39)),
                                     shift: SIMD4(sh[0] - fl[0], sh[1] - fl[1], sh[2] - fl[2], sh[3] - fl[3]),
                                     worldShift: SIMD3(sh[6] - fl[6], sh[7] - fl[7], sh[8] - fl[8]))
            }
            for ci in RHLESkyDome.skyCalls(f) {
                let c = f.calls[ci]
                // world (camera-relative, the call's model-view applied) -> framebuffer clip, as the interpreter projects it: the
                // call's projection, then its viewport within the framebuffer, z remapped to (z + w) / 2 (as RHLERenderer.drawModel)
                let W = Float(f.fbW), H = Float(f.fbH)
                let vsx = Float(c.vpScale.x) / 4, vsy = Float(c.vpScale.y) / 4, vtx = Float(c.vpTrans.x) / 4, vty = Float(c.vpTrans.y) / 4
                let viewport = simd_float4x4(SIMD4(2 * vsx / W, 0, 0, 0), SIMD4(0, 2 * vsy / H, 0, 0), SIMD4(0, 0, 0.5, 0),
                                             SIMD4(2 * vtx / W - 1, 1 - 2 * vty / H, 0.5, 1))
                let project = viewport * c.proj
                let draws = f.draws.indices.filter { i in
                    let d = f.draws[i]
                    return d.call == ci && d.kind == 0 && d.n >= 3 && d.first + d.n <= f.vertexCount
                }
                let corners = draws.flatMap { i in (f.draws[i].first..<(f.draws[i].first + f.draws[i].n)).map { vertex($0) } }
                // the projection must give the game's own positions (else the draw list is not what this assumes)
                guard !corners.isEmpty, corners.allSatisfy({ simd_length(project * SIMD4($0.world, 1) - $0.pos) <= 1e-3 * max(1, abs($0.pos.w)) })
                else { continue }
                let surface = RHLESkySurface(axis: known.axis(points: corners.map { $0.world }, call: c, object: f.objects[c.objectIndex].entry),
                                             project: project)
                for i in draws {
                    let d = f.draws[i]
                    let texture = d.tex.first ?? -1
                    // the draw's triangles, grouped into panels (same texture: the draw's; same angle range)
                    var groups: [(range: SIMD2<Float>?, triangles: [Int])] = []
                    for t in stride(from: d.first, to: d.first + d.n - 2, by: 3) {
                        let tri = RHLESkyTriangle(corners: [vertex(t), vertex(t + 1), vertex(t + 2)], call: ci, texture: texture, surface: surface)
                        triangles.append(tri)
                        let range = tri.angleRange
                        if let r = range, let g = groups.firstIndex(where: { $0.range.map { simd_distance($0, r) < 1e-3 } ?? false }) {
                            groups[g].triangles.append(triangles.count - 1)
                        } else { groups.append((range, [triangles.count - 1])) }
                    }
                    var list: [RHLESkySpan] = []
                    for g in groups {
                        var tris: [RHLESkyVertex] = []
                        for t in g.triangles { let c = triangles[t].corners; surface.round(c[0], c[1], c[2], into: &tris) }
                        var panel: Int? = nil
                        if g.range != nil { panels.append(g.triangles); panel = panels.count - 1 }
                        list.append(RHLESkySpan(first: out.count / recordSize, count: tris.count, panel: panel))
                        for v in tris { v.append(to: &out) }
                    }
                    spans[i] = list
                }
            }
        }
        }
        guard !spans.isEmpty else { return nil }
        vertexData = out
    }
}

/// Some of a sky draw's rounded vertices: one panel's (panel: its index in RHLESkyDome.panels), or triangles of no panel.
struct RHLESkySpan {
    var first: Int, count: Int
    var panel: Int?
}

/// One of the game's sky triangles, with what the seams need of it (RHLESkySeams).
struct RHLESkyTriangle {
    let corners: [RHLESkyVertex]
    let call: Int               // the sky call (one per view) it belongs to
    let texture: Int            // frame texture of tile 0 (-1 none)
    let surface: RHLESkySurface
    /// The corner on the axis (a lid's centre), if any.
    let apex: Int?
    /// The angles of the corners off the axis, unwrapped about the first of them (nan on the axis).
    let angles: [Float]

    init(corners: [RHLESkyVertex], call: Int, texture: Int, surface: RHLESkySurface) {
        self.corners = corners; self.call = call; self.texture = texture; self.surface = surface
        let r = corners.map { surface.radius($0) }, rmax = r.max() ?? 0
        let near = (0..<3).filter { r[$0] < RHLESkySurface.apexRadius * rmax }
        let ap = near.count == 1 ? near[0] : nil
        apex = ap
        let ref = (0..<3).first { $0 != ap }!
        let a0 = surface.angle(corners[ref])
        angles = (0..<3).map { $0 == ap ? .nan : a0 + RHLESkySurface.wrapped(surface.angle(corners[$0]) - a0) }
    }

    /// (lowest, highest) angle of a triangle with no corner on the axis; nil for a lid's.
    var angleRange: SIMD2<Float>? {
        guard apex == nil else { return nil }
        return SIMD2(angles.min()!, angles.max()!)
    }
    /// The angle `angle` unwrapped near this triangle's corners.
    func near(_ angle: Float) -> Float {
        let a = angles[apex == 0 ? 1 : 0]
        return a + RHLESkySurface.wrapped(angle - a)
    }

    /// Barycentric weights of (angle, height) in the triangle's (angle, height) plane (extrapolated outside it); nil for a lid
    /// or a triangle with no area there.
    func weights(angle: Float, height: Float) -> SIMD3<Float>? {
        guard apex == nil else { return nil }
        let a = angles
        let p = (0..<3).map { SIMD2(a[$0], corners[$0].world.y) }
        let e1 = p[1] - p[0], e2 = p[2] - p[0], q = SIMD2(near(angle), height) - p[0]
        let det = e1.x * e2.y - e1.y * e2.x
        guard abs(det) > 1e-9 else { return nil }
        let l1 = (q.x * e2.y - q.y * e2.x) / det, l2 = (e1.x * q.y - e1.y * q.x) / det
        return SIMD3(1 - l1 - l2, l1, l2)
    }

    /// Texture coordinates at (angle, height), and whether the point is inside the triangle (within `margin`, in weights).
    func st(angle: Float, height: Float, margin: Float = 1e-4) -> (st: SIMD2<Float>, inside: Bool)? {
        if let w = weights(angle: angle, height: height) {
            return (corners[0].st * w.x + corners[1].st * w.y + corners[2].st * w.z, min(w.x, w.y, w.z) >= -margin)
        }
        guard let ap = apex else { return nil }
        // a lid: across its rim edge by angle, then up to the apex by height (the fan RHLESkySurface.round draws)
        let r0 = corners[(ap + 1) % 3], r1 = corners[(ap + 2) % 3], top = corners[ap]
        let a0 = surface.angle(r0), span = RHLESkySurface.wrapped(surface.angle(r1) - a0)
        guard abs(span) > 1e-6 else { return nil }
        let u = RHLESkySurface.wrapped(angle - a0) / span
        let rimY = r0.world.y + (r1.world.y - r0.world.y) * u
        guard abs(top.world.y - rimY) > 1e-3 else { return nil }
        let v = (height - rimY) / (top.world.y - rimY)
        let rim = r0.st + (r1.st - r0.st) * u
        return (rim + (top.st - rim) * v, u >= -margin && u <= 1 + margin && v >= -margin && v <= 1 + margin)
    }
}

/// The sky's surface of revolution: its axis (x, z in the draw list's world space) and the projection to framebuffer clip.
struct RHLESkySurface {
    let axis: SIMD2<Float>
    let project: simd_float4x4

    func offset(_ v: RHLESkyVertex) -> SIMD2<Float> { SIMD2(v.world.x - axis.x, v.world.z - axis.y) }
    func angle(_ v: RHLESkyVertex) -> Float { let o = offset(v); return atan2(o.y, o.x) }
    func radius(_ v: RHLESkyVertex) -> Float { simd_length(offset(v)) }
    static func wrapped(_ a: Float) -> Float {
        var t = a.truncatingRemainder(dividingBy: 2 * .pi)
        if t > .pi { t -= 2 * .pi } else if t <= -.pi { t += 2 * .pi }
        return t
    }
    static let lineStep = Float(RHLESkyDome.sliceDegrees) * .pi / 180
    /// A corner nearer the axis than this fraction of its triangle's farthest corner is a lid's centre (the apex of a fan).
    static let apexRadius: Float = 0.1

    /// The fraction along edge (a, b), taken in a fixed order, where cutting line k (angle k * sliceDegrees) crosses it; nil
    /// when it does not cross inside the edge (within `endTolerance` of an end counts as at the end). The same for (a, b)
    /// and (b, a).
    func crossingFraction(_ a: RHLESkyVertex, _ b: RHLESkyVertex, line k: Int) -> (p: RHLESkyVertex, q: RHLESkyVertex, u: Float)? {
        let ordered = (a.world.x, a.world.y, a.world.z) < (b.world.x, b.world.y, b.world.z)
        let (p, q) = ordered ? (a, b) : (b, a)
        let ap = angle(p)
        let span = RHLESkySurface.wrapped(angle(q) - ap)
        guard abs(span) > 1e-6 else { return nil }
        let u = RHLESkySurface.wrapped(Float(k) * RHLESkySurface.lineStep - ap) / span
        guard u > RHLESkySurface.endTolerance && u < 1 - RHLESkySurface.endTolerance else { return nil }
        return (p, q, u)
    }
    static let endTolerance: Float = 1e-4
    /// A corner this close in angle (radians) to a cutting line is on it: at most endTolerance of a quarter turn, the widest
    /// triangle rounded.
    static let cornerTolerance: Float = 2e-4

    /// The point where cutting line k crosses edge (a, b), on the surface (nil: no crossing). Bit-identical for (a, b) and (b, a).
    func crossing(_ a: RHLESkyVertex, _ b: RHLESkyVertex, line k: Int) -> RHLESkyVertex? {
        guard let (p, q, u) = crossingFraction(a, b, line: k) else { return nil }
        let r = radius(p) + (radius(q) - radius(p)) * u
        let dir = RHLESkyDome.lineDirections[k]
        var v = RHLESkyVertex(pos: .zero, st: p.st + (q.st - p.st) * u,
                              world: SIMD3(axis.x + r * dir.x, p.world.y + (q.world.y - p.world.y) * u, axis.y + r * dir.y),
                              rgba: p.rgba + (q.rgba - p.rgba) * u,
                              shift: p.shift + (q.shift - p.shift) * u, worldShift: p.worldShift + (q.worldShift - p.worldShift) * u)
        v.pos = project * SIMD4(v.world, 1)
        return v
    }

    /// The cutting lines that cross edge (a, b) (crossingFraction), in order from a.
    func lines(_ a: RHLESkyVertex, _ b: RHLESkyVertex) -> [Int] {
        let aa = angle(a), span = RHLESkySurface.wrapped(angle(b) - aa)
        let lo = min(aa, aa + span), hi = max(aa, aa + span)
        let first = Int((lo / RHLESkySurface.lineStep).rounded(.down)), last = Int((hi / RHLESkySurface.lineStep).rounded(.up))
        let n = RHLESkyDome.lineCount
        let ks = (first...last).map { (($0 % n) + n) % n }.filter { crossingFraction(a, b, line: $0) != nil }
        return span >= 0 ? ks : ks.reversed()
    }

    /// Triangle (a, b, c) on the surface, appended to `out` as triangles.
    func round(_ a: RHLESkyVertex, _ b: RHLESkyVertex, _ c: RHLESkyVertex, into out: inout [RHLESkyVertex]) {
        let tri = [a, b, c]
        let r = tri.map { radius($0) }
        let rmax = r.max() ?? 0
        let onAxis = r.map { $0 < RHLESkySurface.apexRadius * rmax }   // a lid's centre (on tracks 4 and 6 a little off the axis)
        guard rmax > 0, onAxis.filter({ $0 }).count <= 1 else { out.append(contentsOf: tri); return }
        // angles unwrapped about the first corner off the axis
        let ref = onAxis.firstIndex(of: false)!
        let a0 = angle(tri[ref])
        let unwrapped = (0..<3).map { onAxis[$0] ? Float.nan : a0 + RHLESkySurface.wrapped(angle(tri[$0]) - a0) }
        let rim = unwrapped.filter { !$0.isNaN }
        guard rim.max()! - rim.min()! < .pi / 2 else { out.append(contentsOf: tri); return }
        if let apex = onAxis.firstIndex(of: true) {
            // a lid triangle: a fan from the apex over its rim edge cut at the lines
            let r0 = tri[(apex + 1) % 3], r1 = tri[(apex + 2) % 3]
            let rimPoints = [r0] + lines(r0, r1).compactMap { crossing(r0, r1, line: $0) } + [r1]
            for k in 0..<(rimPoints.count - 1) { out.append(tri[apex]); out.append(rimPoints[k]); out.append(rimPoints[k + 1]) }
            return
        }
        // pieces between consecutive cut angles: the corners in that range and the edges' crossings at its two lines, in
        // order around the piece (the piece is convex), fanned from the first
        struct Corner { var vertex: RHLESkyVertex; var at: SIMD2<Float> }   // at: (unwrapped angle, height)
        var cuts: [(angle: Float, line: Int)] = []
        for e in 0..<3 {
            let p = tri[e], q = tri[(e + 1) % 3]
            for k in lines(p, q) {
                let la = a0 + RHLESkySurface.wrapped(Float(k) * RHLESkySurface.lineStep - a0)
                if !cuts.contains(where: { $0.line == k }) { cuts.append((la, k)) }
            }
        }
        guard !cuts.isEmpty else { out.append(contentsOf: tri); return }
        cuts.sort { $0.angle < $1.angle }
        let bounds: [(angle: Float, line: Int?)] = [(rim.min()!, nil)] + cuts.map { ($0.angle, Optional($0.line)) } + [(rim.max()!, nil)]
        for s in 0..<(bounds.count - 1) {
            let lo = bounds[s], hi = bounds[s + 1]
            var corners: [Corner] = []
            let tolerance = RHLESkySurface.cornerTolerance   // a corner on a cutting line is a corner of the pieces on both sides
            for k in 0..<3 where unwrapped[k] >= lo.angle - tolerance && unwrapped[k] <= hi.angle + tolerance {
                corners.append(Corner(vertex: tri[k], at: SIMD2(unwrapped[k], tri[k].world.y)))
            }
            for line in [lo.line, hi.line].compactMap({ $0 }) {
                let la = line == lo.line ? lo.angle : hi.angle
                for e in 0..<3 {
                    if let v = crossing(tri[e], tri[(e + 1) % 3], line: line) { corners.append(Corner(vertex: v, at: SIMD2(la, v.world.y))) }
                }
            }
            guard corners.count >= 3 else { continue }
            let centre = corners.reduce(SIMD2<Float>.zero) { $0 + $1.at } / Float(corners.count)
            // order around the centre, (angle, height) scaled to comparable units by the radius
            let scale = SIMD2<Float>(rmax, 1)
            corners.sort { x, y in
                let dx = (x.at - centre) * scale, dy = (y.at - centre) * scale
                return atan2(dx.y, dx.x) < atan2(dy.y, dy.x)
            }
            for k in 1..<(corners.count - 1) { out.append(corners[0].vertex); out.append(corners[k].vertex); out.append(corners[k + 1].vertex) }
        }
    }
}

/// One RDLF vertex record (RHLEFrame.vertexData: f32 pos[4], f32 st[2], f32 world[3], u8 rgba[4]).
struct RHLESkyVertex {
    var pos: SIMD4<Float>
    var st: SIMD2<Float>
    var world: SIMD3<Float>
    var rgba: SIMD4<Float>     // 0...255
    /// how far the vertex drawn is from this one (clip and world position): zero without draw-time interpolation
    var shift: SIMD4<Float> = .zero
    var worldShift: SIMD3<Float> = .zero

    func append(to d: inout Data) {
        let shown = pos + shift, shownWorld = world + worldShift
        let f: [Float] = [shown.x, shown.y, shown.z, shown.w, st.x, st.y, shownWorld.x, shownWorld.y, shownWorld.z]
        f.withUnsafeBytes { d.append(contentsOf: $0) }
        d.append(contentsOf: (0..<4).map { UInt8(max(0, min(255, rgba[$0].rounded()))) })
    }
}

/// The sky's axis, kept in the sky model's own space across frames (a frame may show too little of a ring to fit it).
final class RHLESkyAxis {
    private var model: (object: UInt32, centre: SIMD3<Float>)?

    /// The axis (x, z in world space) for the sky call `call` of object `object` whose visible vertices are `points`.
    func axis(points: [SIMD3<Float>], call c: RHLEObjCall, object: UInt32) -> SIMD2<Float> {
        let rotation = simd_float3x3(SIMD3(c.mv.columns.0.x, c.mv.columns.0.y, c.mv.columns.0.z),
                                     SIMD3(c.mv.columns.1.x, c.mv.columns.1.y, c.mv.columns.1.z),
                                     SIMD3(c.mv.columns.2.x, c.mv.columns.2.y, c.mv.columns.2.z))
        let origin = SIMD3(c.mv.columns.3.x, c.mv.columns.3.y, c.mv.columns.3.z)
        if let centre = RHLESkyAxis.fit(points), rotation.determinant != 0 {
            // world = local * mv (row vectors): local = (world - origin) * mv^-1; simd's matrix * vector is that product transposed
            model = (object, rotation.inverse * (SIMD3(centre.x, origin.y, centre.y) - origin))
        }
        guard let m = model, m.object == object else { return SIMD2(origin.x, origin.z) }
        let world = rotation * m.centre + origin
        return SIMD2(world.x, world.z)
    }

    /// The centre (x, z) of the circles through the points at each height that has at least three, averaged by point count;
    /// nil when no height has three points on one circle (within 0.5% of its radius).
    static func fit(_ points: [SIMD3<Float>]) -> SIMD2<Float>? {
        var rings: [Int: [SIMD2<Double>]] = [:]
        for p in points {
            let q = SIMD2(Double(p.x), Double(p.z))
            let key = Int(p.y.rounded())
            if !(rings[key]?.contains { simd_distance($0, q) < 1 } ?? false) { rings[key, default: []].append(q) }
        }
        var sum = SIMD2<Double>.zero, weight = 0.0
        for ring in rings.values where ring.count >= 3 {
            // least squares x^2 + z^2 = 2 cx x + 2 cz z + k
            var ata = simd_double3x3(0), atb = SIMD3<Double>.zero
            for q in ring {
                let row = SIMD3(2 * q.x, 2 * q.y, 1)
                ata += simd_double3x3(rows: [row * row.x, row * row.y, row * row.z])
                atb += row * simd_length_squared(q)
            }
            guard abs(ata.determinant) > 1e-9 else { continue }
            let sol = ata.inverse * atb
            let centre = SIMD2(sol.x, sol.y)
            let r = (sol.z + simd_length_squared(centre)).squareRoot()
            guard r.isFinite, r > 0, ring.allSatisfy({ abs(simd_distance($0, centre) - r) < 0.005 * r }) else { continue }
            sum += centre * Double(ring.count); weight += Double(ring.count)
        }
        guard weight > 0 else { return nil }
        return SIMD2(Float(sum.x / weight), Float(sum.y / weight))
    }
}
