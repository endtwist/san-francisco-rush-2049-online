// RenderHLE — the round sky's seams (high quality; NOT the N64's look).
//
// Each sky panel has a texture of its own, clamped at its edges (track 1: 64 x 32, one per 36-degree panel), so bilinear
// filtering stops at every panel edge: the last half texel of each side is flat and the two meet in a hard line, a seam at
// every corner of the sky (and where the wall meets the band above it). A pack's panels, from other sources, can also
// simply not match across an edge.
//
// With high quality a clamped panel is drawn from a padded copy of its texture: one texel wider on every side, the border
// and a cross-fade band `crossfadeTexels` deep on each side of the panel's edge filled from the panel across that edge,
// sampled at the same point of the sky (through the two panels' (angle, height) -> st maps: RHLESkyTriangle). At distance d
// from the edge (texels, negative inside) the colour is mix(own, neighbour, (d + band) / (2 band)): both panels show the
// same mix at the same point, so the sky is continuous across the edge; the art further in is untouched. An edge with no
// panel across it in the frame (the sky's bottom; off screen) keeps the clamp. The renderer samples the padded copy with the
// tile moved by the padding (one texel) and the texture size grown by two.

import Foundation
import simd

/// An image to pad or sample (RGBA8), with the N64 texture size it stands for and its address modes (0 wrap, 1 mirror, 2 clamp).
struct RHLESkyImage {
    let w: Int, h: Int
    let rgba: [UInt8]
    let texW: Int, texH: Int
    let modeS: Int, modeT: Int

    /// Bilinear sample at texture coordinates st (N64 texels: texel i's centre at i), with the image's address modes.
    func sample(_ st: SIMD2<Float>) -> SIMD4<Float> {
        let kx = Float(w) / Float(texW), ky = Float(h) / Float(texH)
        let x = (st.x + 0.5) * kx - 0.5, y = (st.y + 0.5) * ky - 0.5
        let x0 = Int(x.rounded(.down)), y0 = Int(y.rounded(.down))
        let fx = x - Float(x0), fy = y - Float(y0)
        func address(_ i: Int, _ n: Int, _ mode: Int) -> Int {
            switch mode {
            case 2: return min(max(i, 0), n - 1)
            case 1: let p = ((i % (2 * n)) + 2 * n) % (2 * n); return p < n ? p : 2 * n - 1 - p
            default: return ((i % n) + n) % n
            }
        }
        func texel(_ i: Int, _ j: Int) -> SIMD4<Float> {
            let o = (address(j, h, modeT) * w + address(i, w, modeS)) * 4
            return SIMD4(Float(rgba[o]), Float(rgba[o + 1]), Float(rgba[o + 2]), Float(rgba[o + 3]))
        }
        let top = texel(x0, y0) * (1 - fx) + texel(x0 + 1, y0) * fx
        let bottom = texel(x0, y0 + 1) * (1 - fx) + texel(x0 + 1, y0 + 1) * fx
        return top * (1 - fy) + bottom * fy
    }
}

enum RHLESkySeams {
    /// Half the width of the cross-fade at a panel's edge, in N64 texels.
    static let crossfadeTexels: Float = 1
    /// The padding on every side of a padded texture, in N64 texels.
    static let paddingTexels = 1

    /// A panel's padded texture: what makes it (the panel, its triangles across its edges) and the key that names it.
    struct Plan {
        let panel: [Int]          // RHLESkyDome.triangles of the panel
        let neighbours: [Int]     // triangles across its edges
        let key: UInt64
    }

    /// The padding plan of panel `p` of `dome`, or nil when it has none (not clamped on both axes, no texture, no neighbour).
    static func plan(panel p: Int, dome: RHLESkyDome, frame f: RHLEFrame) -> Plan? {
        let own = dome.panels[p]
        let first = dome.triangles[own[0]]
        guard first.texture >= 0, first.texture < f.textures.count else { return nil }
        let info = f.textures[first.texture]
        guard info.modeS == 2, info.modeT == 2, info.w > 0, info.h > 0 else { return nil }
        // probe a quarter texel outside each boundary edge of the panel (three points along it) for the triangle there
        guard let toSky = PanelMap(panel: own, dome) else { return nil }
        var neighbours: [Int] = []
        for e in boundary(own, dome) {
            for u: Float in [0.2, 0.5, 0.8] {
                let at = toSky.position(e.a + (e.b - e.a) * u + e.normal * 0.25)
                if let t = triangle(at: at.x, at.y, call: first.call, excluding: own, dome), !neighbours.contains(t) { neighbours.append(t) }
            }
        }
        guard !neighbours.isEmpty else { return nil }
        // the key: the panel's texture and geometry and its neighbours', relative to the panel's first corner
        let a0 = first.surface.angle(first.corners[0]), y0 = first.corners[0].world.y
        var h: UInt64 = 0xcbf29ce484222325
        func mix(_ v: UInt64) { h = (h ^ v) &* 0x100000001b3 }
        func mix(_ x: Float, _ q: Float) { mix(UInt64(bitPattern: Int64((x / q).rounded()))) }
        for t in own + [-1] + neighbours {
            guard t >= 0 else { mix(0xFFFF); continue }
            let tri = dome.triangles[t]
            mix(tri.texture >= 0 && tri.texture < f.textures.count ? f.textures[tri.texture].key : 0)
            for c in tri.corners {
                mix(c.st.x, 1.0 / 16); mix(c.st.y, 1.0 / 16)
                mix(RHLESkySurface.wrapped(tri.surface.angle(c) - a0), 1e-3); mix(c.world.y - y0, 1)
                mix(tri.surface.radius(c) / 1000, 1e-2)
            }
        }
        return Plan(panel: own, neighbours: neighbours, key: h)
    }

    /// The padded image of a plan: `image(texture)` gives a frame texture's image as the renderer samples it.
    static func padded(_ plan: Plan, dome: RHLESkyDome, image: (Int) -> RHLESkyImage?) -> RHLESkyImage? {
        let own = plan.panel
        guard let src = image(dome.triangles[own[0]].texture), let toSky = PanelMap(panel: own, dome) else { return nil }
        let kx = Float(src.w) / Float(src.texW), ky = Float(src.h) / Float(src.texH)
        let padX = max(1, Int((Float(paddingTexels) * kx).rounded())), padY = max(1, Int((Float(paddingTexels) * ky).rounded()))
        let w = src.w + 2 * padX, h = src.h + 2 * padY
        var out = [UInt8](repeating: 0, count: w * h * 4)
        let edges = boundary(own, dome)
        let ownTriangles = own.map { dome.triangles[$0].corners.map { $0.st } }
        let across = plan.neighbours.map { (triangle: dome.triangles[$0], image: image(dome.triangles[$0].texture)) }
        let band = crossfadeTexels
        for py in 0..<h {
            for px in 0..<w {
                let sx = px - padX, sy = py - padY
                let st = SIMD2((Float(sx) + 0.5) / kx - 0.5, (Float(sy) + 0.5) / ky - 0.5)
                var colour: SIMD4<Float>
                if sx >= 0 && sx < src.w && sy >= 0 && sy < src.h {
                    let o = (sy * src.w + sx) * 4
                    colour = SIMD4(Float(src.rgba[o]), Float(src.rgba[o + 1]), Float(src.rgba[o + 2]), Float(src.rgba[o + 3]))
                } else {
                    colour = src.sample(st)
                }
                // the nearest edge of the panel, the signed distance to it, and the panel across it there
                if let (edge, d) = nearest(st, edges, ownTriangles), d > -band {
                    let sky = toSky.position(st)
                    let probe = toSky.position(edge.a + (edge.b - edge.a) * edge.fraction(st) + edge.normal * 0.25)
                    if let n = across.first(where: { $0.triangle.st(angle: probe.x, height: probe.y)?.inside ?? false }),
                       let img = n.image, let there = n.triangle.st(angle: sky.x, height: sky.y) {
                        let r = min(max((d + band) / (2 * band), 0), 1)
                        colour = colour * (1 - r) + img.sample(there.st) * r
                    }
                }
                let o = (py * w + px) * 4
                for k in 0..<4 { out[o + k] = UInt8(min(max(colour[k].rounded(), 0), 255)) }
            }
        }
        return RHLESkyImage(w: w, h: h, rgba: out, texW: src.texW + 2 * paddingTexels, texH: src.texH + 2 * paddingTexels,
                            modeS: 2, modeT: 2)
    }

    /// A panel's texture point st -> its (angle, height) on the sky (its first triangle's map, extrapolated past the panel).
    struct PanelMap {
        let p0: SIMD2<Float>, s0: SIMD2<Float>
        let m: simd_float2x2      // (angle, height) - p0 = m (st - s0)
        init?(panel: [Int], _ dome: RHLESkyDome) {
            let tri = dome.triangles[panel[0]]
            guard tri.apex == nil else { return nil }
            let p = (0..<3).map { SIMD2(tri.angles[$0], tri.corners[$0].world.y) }, s = tri.corners.map { $0.st }
            let P = simd_float2x2(p[1] - p[0], p[2] - p[0]), S = simd_float2x2(s[1] - s[0], s[2] - s[0])
            guard abs(P.determinant) > 1e-9, abs(S.determinant) > 1e-9 else { return nil }
            p0 = p[0]; s0 = s[0]; m = P * S.inverse
        }
        func position(_ st: SIMD2<Float>) -> SIMD2<Float> { p0 + m * (st - s0) }
    }

    /// An edge of a panel's outline in texture space, and its outward normal.
    struct Edge {
        let a: SIMD2<Float>, b: SIMD2<Float>
        let normal: SIMD2<Float>
        func fraction(_ p: SIMD2<Float>) -> Float {
            let d = b - a
            return min(max(simd_dot(p - a, d) / max(simd_length_squared(d), 1e-12), 0), 1)
        }
    }

    /// The outline of a panel (its triangles' edges not shared by two of them), in texture space.
    static func boundary(_ panel: [Int], _ dome: RHLESkyDome) -> [Edge] {
        var edges: [(a: SIMD2<Float>, b: SIMD2<Float>, opposite: SIMD2<Float>)] = []
        for t in panel {
            let c = dome.triangles[t].corners.map { $0.st }
            for k in 0..<3 { edges.append((c[k], c[(k + 1) % 3], c[(k + 2) % 3])) }
        }
        func same(_ x: SIMD2<Float>, _ y: SIMD2<Float>) -> Bool { simd_distance(x, y) < 1e-3 }
        return edges.enumerated().compactMap { (i, e) in
            let shared = edges.enumerated().contains { (j, o) in j != i && ((same(o.a, e.a) && same(o.b, e.b)) || (same(o.a, e.b) && same(o.b, e.a))) }
            guard !shared, !same(e.a, e.b) else { return nil }
            let d = simd_normalize(e.b - e.a)
            var n = SIMD2(d.y, -d.x)
            if simd_dot(n, e.opposite - e.a) > 0 { n = -n }
            return Edge(a: e.a, b: e.b, normal: n)
        }
    }

    /// The edge of `edges` nearest st and the signed distance to the panel's outline (texels; negative inside); the panel is
    /// `triangles` in texture space.
    static func nearest(_ st: SIMD2<Float>, _ edges: [Edge], _ triangles: [[SIMD2<Float>]]) -> (Edge, Float)? {
        var best: (Edge, Float)? = nil
        for e in edges {
            let d = simd_distance(st, e.a + (e.b - e.a) * e.fraction(st))
            if best == nil || d < best!.1 { best = (e, d) }
        }
        guard let (e, d) = best else { return nil }
        let inside = triangles.contains { c in
            func side(_ a: SIMD2<Float>, _ b: SIMD2<Float>) -> Float { (b.x - a.x) * (st.y - a.y) - (b.y - a.y) * (st.x - a.x) }
            let s0 = side(c[0], c[1]), s1 = side(c[1], c[2]), s2 = side(c[2], c[0])
            return (s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0)
        }
        return (e, inside ? -d : d)
    }

    /// The triangle of sky call `call` (not of `excluding`) whose (angle, height) area holds the point.
    static func triangle(at angle: Float, _ height: Float, call: Int, excluding: [Int], _ dome: RHLESkyDome) -> Int? {
        dome.triangles.indices.first { t in
            dome.triangles[t].call == call && !excluding.contains(t) && (dome.triangles[t].st(angle: angle, height: height)?.inside ?? false)
        }
    }
}
