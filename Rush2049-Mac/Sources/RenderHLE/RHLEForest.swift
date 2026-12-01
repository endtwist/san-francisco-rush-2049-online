// RenderHLE — volumetric trees and forest walls (high quality; NOT the N64's look; view only).
//
// How the game draws them (tracks 1-6): track geometry fixed in the world, inside the TRACK<n>L object calls, one draw per
// texture.
//  - A tree is two (or three) vertical cards crossing near the trunk, each a quad of the tree's 64 x 64 CI4 texture with an
//    alpha cut-out (ALPHA_CVG_SEL), stored trunk first (t = 0 at the ground, +t up). Back faces are culled.
//  - A forest wall is a long vertical strip (2,000-12,000 units) of a horizontally repeating forest texture, opaque below a
//    ragged canopy line. Its quads are often trapezoids on a slope (each triangle has its own texel map).
// Both are recognised by their tile-0 texture key (RHLEForestCatalog).
//
// With high quality (RHLEConfig.trees3D):
//  - when the pack has tree models (RHLEForestModels, models/trees/trees.json), each mapped tree becomes a 3D model at the cards'
//    trunk, and each mapped wall 4 staggered rows of them along and behind its strip, the strip cut down to a dark understory;
//  - a catalogued tree the models do not map keeps its own art in 3D (RHLETreeMeshBuilder): a pine as its texture revolved round
//    the trunk, a leafy tree as its crossed cards plus more of them; an unmapped wall gets 3 layers of its own strip behind it
//    (wallLayers).
// Variation per instance comes from its model-space position (stable frame to frame, the same on every machine). Levels of detail
// by screen size, cross-faded by a dither. A frame only fills instance buffers. The GL / WebGL 2 port is
// Rush2049-Win/src/hle_forest.c.

import Foundation
import Metal
import simd

/// Which textures are trees and forest walls.
enum RHLEForestCatalog {
    enum Shape { case pine, leafy }
    /// Crossed-card tree textures (tile-0 key) and their shape.
    static let trees: [UInt64: Shape] = [
        0xDF104537324CEF21: .pine, 0x72D269A74C4B9EEB: .pine, 0xA800C505A3A256D7: .pine, 0x8B44DF6C1EE7798D: .pine,
        0xDC68FEB75B32EAE2: .pine, 0x910605771435C1BA: .pine,
        0x507FA5BC03278EA3: .leafy, 0x173F77FCFE18CB4E: .leafy, 0x6BD125F20FA15D86: .leafy, 0x04C48B7E06843C40: .leafy,
        0x934F6F1C0AC1E1AB: .leafy, 0xA16C85AF7ED681EA: .leafy, 0x403F415644727DD5: .leafy, 0x737C77ABE8C6D1A4: .leafy,
        0xB5253340A1D833B3: .leafy, 0x97253C1C14F9CA21: .leafy, 0x0389603161FC28EB: .leafy, 0x751E15ADFD210AE3: .leafy,
        0x3B6DA6709950890D: .leafy, 0x74F74F02E76E112B: .leafy,
        0x27CA0C8AA8FF80C2: .pine, 0x6928450A9B9B7C24: .pine,   // cypresses (tracks 3, 2, battle 7)
        0xE7FD813C8AC981EF: .leafy,   // track 1's small yellow tree
    ]
    /// Forest-wall strip textures and the shape of the trees grown along them.
    static let walls: [UInt64: Shape] = [
        0x18BA175BA2D14107: .pine,    // tracks 1, 2, 4, 6
        0x4264D711BA707EF1: .pine,    // track 2
        0xA5E1CFEBE70D763D: .pine,    // track 3 (a wall's end piece)
        0x958D91694FFC4166: .pine,    // track 3
        0x38F27B8E8A824DEA: .leafy,   // track 2
        0x37FA2D82FB78C85B: .pine,    // track 5, battle 3 (an end piece)
        0xC66A8D09260BA875: .pine,    // track 5, battle 3
        0xD20126E512688591: .leafy,   // track 2 (an end piece)
    ]
    enum Kind { case tree(Shape), wall(Shape) }
    static func kind(of d: RHLEDraw, frame f: RHLEFrame) -> Kind? {
        guard d.kind == 0, d.n >= 3, let i = d.tex.first, i >= 0, i < f.textures.count else { return nil }
        let key = f.textures[i].key
        if let s = trees[key] { return .tree(s) }
        if let s = walls[key] { return .wall(s) }
        return nil
    }
}

/// A small deterministic generator (SplitMix64): the same trees on every machine and every frame.
struct RHLEForestRandom {
    var state: UInt64
    init(_ seed: UInt64) { state = seed &+ 0x9E3779B97F4A7C15 }
    mutating func next() -> UInt64 {
        state = state &+ 0x9E3779B97F4A7C15
        var z = state
        z = (z ^ (z >> 30)) &* 0xBF58476D1CE4E5B9
        z = (z ^ (z >> 27)) &* 0x94D049BB133111EB
        return z ^ (z >> 31)
    }
    /// 0 ..< 1
    mutating func unit() -> Float { Float(next() >> 40) / Float(1 << 24) }
    mutating func range(_ a: Float, _ b: Float) -> Float { a + (b - a) * unit() }
    static func hash(_ values: [Int64]) -> UInt64 {
        var h: UInt64 = 0xCBF29CE484222325
        for v in values { h = (h ^ UInt64(bitPattern: v)) &* 0x100000001B3; h ^= h >> 29 }
        return h
    }
}

/// A tree texture's silhouette, in texels (t = 0 at the ground).
struct RHLETreeSilhouette {
    var width: Int, height: Int
    var trunkS: Float
    var trunkRadius: Float
    var canopyBottom: Float, canopyTop: Float
    /// Per row: the canopy's half width about its centre, and the centre's offset from the trunk.
    var radius: [Float], offset: [Float]
    /// Walls: the canopy line (the mean of each column's highest opaque row), and how opaque the texture is.
    var canopyLine: Float
    /// Per row: the opaque texels' first and last column (-1: an empty row), and the texture's RGBA (revolved shells sample it).
    var rowMin: [Float] = [], rowMax: [Float] = []
    var rgba = Data()
    /// Image pixels per game texel: a replacement image (the remaster pack's 128 x 128 Dreamcast / arcade art) is measured at its
    /// own resolution; rows stay its rows, every width and height is in game texels.
    var scale: Float = 1
    /// The game texel height of row r's middle.
    func rowT(_ r: Int) -> Float { (Float(r) + 0.5) / scale }

    init(rgba: Data, width w: Int, height h: Int) {
        width = w; height = h
        var minX = [Int](repeating: Int.max, count: h), maxX = [Int](repeating: -1, count: h), count = [Int](repeating: 0, count: h)
        var columnTop = [Int](repeating: -1, count: w)
        rgba.withUnsafeBytes { (b: UnsafeRawBufferPointer) in
            for y in 0..<h {
                for x in 0..<w where (y * w + x) * 4 + 3 < b.count && b[(y * w + x) * 4 + 3] > 127 {
                    minX[y] = min(minX[y], x); maxX[y] = max(maxX[y], x); count[y] += 1
                    columnTop[x] = max(columnTop[x], y)
                }
            }
        }
        let widest = count.max() ?? 0
        // the canopy: the rows with at least a quarter of the widest row's texels (the trunk rows are narrower)
        var bottom = h, top = 0
        for y in 0..<h where widest > 0 && count[y] * 4 >= widest { bottom = min(bottom, y); top = max(top, y) }
        if bottom > top { bottom = 0; top = h - 1 }
        canopyBottom = Float(bottom); canopyTop = Float(top + 1)
        // the trunk: the opaque texels' mean column below the canopy (else the canopy's middle)
        var trunkSum = 0, trunkCount = 0, trunkRows = 0, trunkWidth = 0
        for y in 0..<bottom where maxX[y] >= 0 { trunkSum += minX[y] + maxX[y] + 1; trunkCount += 2; trunkRows += 1; trunkWidth += maxX[y] - minX[y] + 1 }
        var mid: Float = Float(w) / 2
        if maxX[(bottom + top) / 2] >= 0 { mid = Float(minX[(bottom + top) / 2] + maxX[(bottom + top) / 2] + 1) / 2 }
        trunkS = trunkCount > 0 ? Float(trunkSum) / Float(trunkCount) : mid
        trunkRadius = trunkRows > 0 ? max(1, min(4, Float(trunkWidth) / Float(trunkRows) / 2)) : 1.5
        var r = [Float](repeating: 0, count: h), o = [Float](repeating: 0, count: h)
        for y in 0..<h where maxX[y] >= 0 && y >= bottom {
            r[y] = Float(maxX[y] - minX[y] + 1) / 2
            o[y] = Float(minX[y] + maxX[y] + 1) / 2 - trunkS
        }
        // smoothed over 3 rows (the texture's ragged rows are the cards' and shells' business)
        radius = (0..<h).map { y in
            let ys = [y - 1, y, y + 1].filter { $0 >= 0 && $0 < h && r[$0] > 0 }
            return ys.isEmpty ? 0 : ys.map { r[$0] }.reduce(0, +) / Float(ys.count)
        }
        offset = o
        // a row's span: its opaque texels' extent, narrowed to their count about its middle where they are scattered (a few
        // branch tips in a trunk row would make a wide skirt)
        rowMin = (0..<h).map { y in
            guard maxX[y] >= 0 else { return -1 }
            let mid = Float(minX[y] + maxX[y] + 1) / 2, half = min(Float(maxX[y] - minX[y] + 1), Float(count[y]) * 1.15) / 2
            return mid - half
        }
        rowMax = (0..<h).map { y in
            guard maxX[y] >= 0 else { return -1 }
            let mid = Float(minX[y] + maxX[y] + 1) / 2, half = min(Float(maxX[y] - minX[y] + 1), Float(count[y]) * 1.15) / 2
            return mid + half
        }
        self.rgba = rgba
        let tops = columnTop.filter { $0 >= 0 }
        canopyLine = tops.isEmpty ? Float(h) : Float(tops.reduce(0, +)) / Float(tops.count) + 1
    }

    /// The silhouette of a replacement image `scale` times the game texture's size, in game texels.
    init(rgba: Data, width w: Int, height h: Int, scale k: Float) {
        self.init(rgba: rgba, width: w, height: h)
        scale = k
        trunkS /= k; trunkRadius /= k; canopyBottom /= k; canopyTop /= k; canopyLine /= k
        radius = radius.map { $0 / k }; offset = offset.map { $0 / k }
        rowMin = rowMin.map { $0 < 0 ? $0 : $0 / k }; rowMax = rowMax.map { $0 < 0 ? $0 : $0 / k }
    }

    func radius(at y: Float) -> Float {
        let i = Int((y * scale).rounded(.down))
        guard i >= 0, i < radius.count else { return 0 }
        return radius[i]
    }
    func offset(at y: Float) -> Float {
        let i = Int((y * scale).rounded(.down))
        guard i >= 0, i < offset.count else { return 0 }
        return offset[i]
    }
    var maxRadius: Float { radius.max() ?? 1 }
}

/// One vertex of a tree mesh (14 floats, RHLEForestShaders RHLETreeVertex): position and volume normal in the tree's texel units
/// (x, z about the trunk, y up from the ground), the texel it samples, the card / shell coordinate of its cut-out mask, and
/// (ambient occlusion, kind, card seed, -).
struct RHLETreeMeshVertex {
    var pos: SIMD3<Float>, normal: SIMD3<Float>, texel: SIMD2<Float>, card: SIMD2<Float>
    var ao: Float, kind: Float, seed: Float, size: Float = 0
    func append(to out: inout [Float]) {
        out += [pos.x, pos.y, pos.z, normal.x, normal.y, normal.z, texel.x, texel.y, card.x, card.y, ao, kind, seed, size]
    }
    static let floats = 14
    /// Kinds (RHLEForestShaders): a revolved shell of a game tree's texture, its opaque core, a leafy tree's art card.
    static let revolvedShell: Float = 6, revolvedCore: Float = 7, artCard: Float = 8
}

/// Builds a species' meshes (the trees the pack's models do not map): `RHLETreeMeshBuilder.levels` levels of detail of one
/// variant, a pine as its art revolved round the trunk (buildRevolved), a leafy tree as more of its own cards (buildArtCards).
struct RHLETreeMeshBuilder {
    static let levels = 3
    static let variants = 4
    let shape: RHLEForestCatalog.Shape
    let silhouette: RHLETreeSilhouette
    /// The texel a point of the tree samples (front projection round the trunk).
    let texel: (SIMD3<Float>, _ trunk: Bool) -> SIMD2<Float>
    var vertices: [RHLETreeMeshVertex] = []

    init(shape: RHLEForestCatalog.Shape, silhouette: RHLETreeSilhouette, texel: @escaping (SIMD3<Float>, Bool) -> SIMD2<Float>) {
        self.shape = shape; self.silhouette = silhouette; self.texel = texel
    }

    /// The game's tree texture as a solid: a surface of revolution round the trunk whose radius at each texture row reaches that
    /// row's farthest opaque texel. Its texels are the card's picture projected flat along the view (the vertex shader takes s from the
    /// vertex's place across the view, t from its height), alpha-cut with the texture's own alpha, so from any side the tree shows
    /// the game's picture and exactly its jagged outline, on a solid body: lit by the sun round its volume (sphere-like normals),
    /// nearer parts in front of farther ones. Smaller, darker shells inside, their texels slid a little, show depth through the
    /// gaps, round an opaque core.
    mutating func buildRevolved(level: Int, rng: inout RHLEForestRandom) {
        if shape == .leafy { buildArtCards(level: level, rng: &rng); return }
        let s = silhouette
        let segments = [32, 20, 12][level], rowStep = max(1, Int(Float([1, 2, 4][level]) * s.scale))
        // shells: the hull (1), two inner ones turned and shifted so the gaps show other texels (parallax), and an opaque dark
        // core so the sky never shows through the middle
        let shells: [(scale: Float, ao: Float, kind: Float)] = [
            [(1, 0.05, RHLETreeMeshVertex.revolvedShell), (0.8, 0.25, RHLETreeMeshVertex.revolvedShell),
             (0.6, 0.45, RHLETreeMeshVertex.revolvedShell), (0.45, 0.6, RHLETreeMeshVertex.revolvedCore)],
            [(1, 0.05, RHLETreeMeshVertex.revolvedShell), (0.72, 0.3, RHLETreeMeshVertex.revolvedShell),
             (0.45, 0.6, RHLETreeMeshVertex.revolvedCore)],
            [(1, 0.1, RHLETreeMeshVertex.revolvedShell), (0.5, 0.6, RHLETreeMeshVertex.revolvedCore)]][level]
        // rings at the row centres, every rowStep rows, over the rows that have opaque texels
        var rows: [Int] = []
        var y = 0
        while y < s.height { if s.rowMax[y] > 0 { rows.append(y) }; y += rowStep }
        if let last = (0..<s.height).last(where: { s.rowMax[$0] > 0 }), rows.last != last { rows.append(last) }
        guard rows.count >= 2 else { return }
        // each row's span, its middle smoothed over a few rows (a leaning canopy leans, but the picture does not zigzag row by row),
        // its half width over 3
        let window = max(2, Int(3 * s.scale))
        func smoothed(_ r: Int, _ radius: Int, _ value: (Int) -> Float) -> Float {
            let near = (r - radius...r + radius).filter { $0 >= 0 && $0 < s.height && s.rowMax[$0] > 0 }
            return near.isEmpty ? 0 : near.map(value).reduce(0, +) / Float(near.count)
        }
        func middle(_ r: Int) -> Float { smoothed(r, window) { (s.rowMin[$0] + s.rowMax[$0]) / 2 } }
        func halfWidth(_ r: Int) -> Float {
            let m = middle(r)
            return smoothed(r, 1) { max(m - s.rowMin[$0], s.rowMax[$0] - m) }   // it covers the row's texels about the middle
        }
        for (shellIndex, shell) in shells.enumerated() {
            let turn = rng.range(0, 1)
            let shift = shellIndex == 0 ? 0 : rng.range(-0.25, 0.25) * s.maxRadius   // the inner shells' texels slide a little
            var rings: [[(p: SIMD3<Float>, n: SIMD3<Float>, row: Int)]] = []
            // the inner shells and the core fill the canopy only (the trunk below it is the hull's alone: one trunk)
            let lowest = Int(s.canopyBottom * s.scale) + (shell.kind == RHLETreeMeshVertex.revolvedCore ? Int(2 * s.scale) : 0)
            let highest = Int(s.canopyTop * s.scale) - (shell.kind == RHLETreeMeshVertex.revolvedCore ? Int(3 * s.scale) : 0)
            let shellRows = shellIndex == 0 ? rows : rows.filter { $0 >= lowest && $0 < highest }
            guard shellRows.count >= 2 else { continue }
            for (ri, r) in shellRows.enumerated() {
                let rPrev = shellRows[max(0, ri - 1)], rNext = shellRows[min(shellRows.count - 1, ri + 1)]
                // below the canopy only the trunk (its few branch-tip texels are no part of the hull)
                let radius = (Float(r) < s.canopyBottom * s.scale ? min(halfWidth(r), s.trunkRadius) : halfWidth(r)) * shell.scale
                let slope = (halfWidth(rNext) - halfWidth(rPrev)) * shell.scale / max(1e-3, s.rowT(rNext) - s.rowT(rPrev))
                rings.append((0...segments).map { j in
                    let a = (Float(j) / Float(segments) + turn) * 2 * .pi
                    let dir = SIMD3(cos(a), 0, sin(a))
                    return (dir * radius + SIMD3(middle(r) - s.trunkS, s.rowT(r), 0), simd_normalize(dir - SIMD3(0, slope, 0)), r)
                })
            }
            for ri in 0..<(rings.count - 1) {
                // a see-through shell leaves a sudden step in width open (a trunk row under the canopy: no flat skirt of bark)
                let w0 = halfWidth(rings[ri][0].row), w1 = halfWidth(rings[ri + 1][0].row)
                if shell.kind == RHLETreeMeshVertex.revolvedShell && max(w0, w1) > 2.5 * max(1, min(w0, w1)) { continue }
                for j in 0..<segments {
                    // the texel is chosen in the vertex shader: the trunk's column (card.x) plus the vertex's place across the view,
                    // plus the shell's slide (card.y)
                    func v(_ q: (p: SIMD3<Float>, n: SIMD3<Float>, row: Int)) -> RHLETreeMeshVertex {
                        RHLETreeMeshVertex(pos: q.p, normal: simd_normalize(q.n * 0.3 + volumeNormal(q.p) * 0.7),
                                           texel: SIMD2(0, s.rowT(q.row)), card: SIMD2(s.trunkS, shift),   // s: trunk + place across (the middle's lean included)
                                           ao: shell.ao, kind: shell.kind, seed: 0)
                    }
                    quad(v(rings[ri][j]), v(rings[ri][j + 1]), v(rings[ri + 1][j + 1]), v(rings[ri + 1][j]))
                }
            }
        }
    }

    /// A leafy tree: the game's own crossed cards, alpha-cut with the art's holes, plus more cards of the same art round the trunk
    /// (every card fixed in the world). The two game cards keep their angles (the second card's angle is the instance's: the
    /// vertex shader turns a card by normal.x times it plus normal.y); two cards between them fill the canopy from other angles,
    /// and narrower copies of the game cards set in front of and behind them show depth through the gaps (parallax). Each
    /// card's texels are the card's picture, so its outline and gaps are the art's; the light uses the canopy sphere's normal.
    /// Only the game cards reach the ground (one trunk); the others cover the canopy rows.
    mutating func buildArtCards(level: Int, rng: inout RHLEForestRandom) {
        let s = silhouette
        let width = Float(s.width) / s.scale, height = Float(s.height) / s.scale
        let grid = [6, 3, 2][level]
        let depth = max(1.5, s.maxRadius * 0.22)
        // (weight of the second card's angle, added angle, depth offset, width scale, art shift, canopy only, ao, extra card)
        typealias Card = (b: Float, add: Float, z: Float, scale: Float, shift: Float, canopyOnly: Bool, ao: Float, extra: Bool)
        var cards: [Card] = [(0, 0, 0, 1, 0, false, 0.05, false), (1, 0, 0, 1, 0, false, 0.05, false)]
        if level < 2 {
            cards += [(0.5, 0, 0, 0.66, rng.range(-2, 2), true, 0.3, true), (0.5, .pi / 2, 0, 0.66, rng.range(-2, 2), true, 0.3, true)]
        }
        if level == 0 {
            for game in 0..<2 {
                for side: Float in [-1, 1] {
                    cards.append((Float(game), 0, side * depth, 0.66, rng.range(-3, 3), true, 0.4, true))
                }
            }
        }
        let bottom = max(0, s.canopyBottom - 1), top = height, centre = (s.canopyBottom + s.canopyTop) / 2
        for c in cards {
            let t0: Float = c.canopyOnly ? bottom : 0
            // the card's texel rectangle (the whole texture across; its rows), its place: u across the trunk, scaled
            func vertex(_ i: Int, _ j: Int) -> RHLETreeMeshVertex {
                let sTex = width * Float(i) / Float(grid), tTex = t0 + (top - t0) * Float(j) / Float(grid)
                // an added card is smaller about the canopy's middle (inside the game cards' outline)
                let u = (sTex - s.trunkS) * c.scale, y = c.extra ? centre + (tTex - centre) * (0.5 + 0.5 * c.scale) : tTex
                return RHLETreeMeshVertex(pos: SIMD3(u, y, c.z), normal: SIMD3(c.b, c.add, 0),
                                          texel: SIMD2(sTex + c.shift, tTex), card: SIMD2(sTex / width, tTex / height), ao: c.ao, kind: RHLETreeMeshVertex.artCard,
                                          seed: c.extra ? 10 : 0)
            }
            for i in 0..<grid {
                for j in 0..<grid {
                    let a = vertex(i, j), b = vertex(i + 1, j), cc = vertex(i + 1, j + 1), d = vertex(i, j + 1)
                    quad(a, b, cc, d)   // both faces: the art from behind is its mirror, as on the game's card plane
                    quad(a, d, cc, b)
                }
            }
        }
    }

    var canopyCentre: Float { (silhouette.canopyBottom + silhouette.canopyTop) / 2 }
    var canopyRadii: SIMD2<Float> { SIMD2(max(1, silhouette.maxRadius), max(1, (silhouette.canopyTop - silhouette.canopyBottom) / 2)) }

    /// The canopy ellipsoid's outward normal at p (shading and self-shadow use the volume, not the card).
    func volumeNormal(_ p: SIMD3<Float>) -> SIMD3<Float> {
        let r = canopyRadii
        let q = SIMD3(p.x / (r.x * r.x), (p.y - canopyCentre) / (r.y * r.y), p.z / (r.x * r.x))
        return simd_length(q) > 1e-6 ? simd_normalize(q) : SIMD3(0, 1, 0)
    }
    mutating func quad(_ a: RHLETreeMeshVertex, _ b: RHLETreeMeshVertex, _ c: RHLETreeMeshVertex, _ d: RHLETreeMeshVertex) {
        vertices += [a, b, c, a, c, d]
    }

    /// One variant's mesh at one level of detail: the game tree's art as a solid (pines) or as more of its cards (leafy trees).
    mutating func build(variant: Int, level: Int, seed: UInt64) {
        var rng = RHLEForestRandom(seed &+ UInt64(variant) &* 0x51ED2701)
        buildRevolved(level: level, rng: &rng)
    }
}


/// A species: its silhouette and its meshes (variants x levels) in one buffer.
final class RHLEForestSpecies {
    let shape: RHLEForestCatalog.Shape
    let silhouette: RHLETreeSilhouette
    let buffer: MTLBuffer
    /// [variant][level]: the first vertex and the vertex count.
    let ranges: [[(first: Int, count: Int)]]
    /// The canopy ellipsoid (centre height, vertical radius, horizontal radius) and the tree's top, texel units.
    let canopy: SIMD4<Float>
    /// The mesh data (14 floats per vertex), for the GL port's tests and the cost table.
    let floats: [Float]

    init?(device: MTLDevice, shape: RHLEForestCatalog.Shape, silhouette s: RHLETreeSilhouette, seed: UInt64,
          texel: @escaping (SIMD3<Float>, Bool) -> SIMD2<Float>) {
        self.shape = shape; silhouette = s
        var out: [Float] = []
        var ranges: [[(Int, Int)]] = []
        var builder = RHLETreeMeshBuilder(shape: shape, silhouette: s, texel: texel)
        for v in 0..<RHLETreeMeshBuilder.variants {
            var row: [(Int, Int)] = []
            for l in 0..<RHLETreeMeshBuilder.levels {
                builder.vertices.removeAll(keepingCapacity: true)
                builder.build(variant: v, level: l, seed: seed)
                row.append((out.count / RHLETreeMeshVertex.floats, builder.vertices.count))
                for vx in builder.vertices { vx.append(to: &out) }
            }
            ranges.append(row)
        }
        self.ranges = ranges
        canopy = SIMD4(builder.canopyCentre, builder.canopyRadii.y, builder.canopyRadii.x, s.canopyTop)
        floats = out
        guard let b = out.withUnsafeBytes({ device.makeBuffer(bytes: $0.baseAddress!, length: max(16, $0.count), options: .storageModeShared) })
        else { return nil }
        buffer = b
    }
}

/// One tree to draw (RHLEForestShaders RHLETreeInstance, 7 float4): the tree's base (world) and seed, its axes (world units per
/// texel unit; x.w the level cross-fade, y.w unused), its colours at the ground and at the top (the game's vertex colours), its
/// canopy ellipsoid.
struct RHLETreeInstance {
    var base = SIMD4<Float>(), axisX = SIMD4<Float>(), axisY = SIMD4<Float>(), axisZ = SIMD4<Float>()
    var colourBottom = SIMD4<Float>(), colourTop = SIMD4<Float>(), canopy = SIMD4<Float>()
    /// A leafy tree's two game cards' vertex colours, RGBA8 (r in the low byte): bottom left, bottom right, top left, top right.
    var cornersA = SIMD4<UInt32>(), cornersB = SIMD4<UInt32>()
    /// A leafy tree's second game card: its trunk point (x, z in the tree's texel units from the base) and its angle.
    var secondCard = SIMD4<Float>()
}

/// The forest pass's uniforms (RHLEForestShaders RHLEForestU): vertex buffer 1 and fragment buffer 1 of the forest draws.
struct RHLEForestU {
    var clip = matrix_identity_float4x4        // world -> framebuffer clip (the call's, fitted from its vertices)
    var prevClip = matrix_identity_float4x4    // world now -> framebuffer clip 1/60 s earlier (the look's motion)
    var xform = SIMD4<Float>(1, 0, 0, 0)       // widescreen x scale, x shift, 1 = prevClip valid, frame number (the dither)
    var sun = SIMD4<Float>(0, 1, 0, 0.85)      // toward the sun (world), strength
    var sunTint = SIMD4<Float>(1, 1, 1, 0.45)  // the sun's tint, the diffuse wrap
    var sky = SIMD4<Float>(1.22, 1.22, 1.24, 0.3)       // ambient from above, how much occlusion darkens
    var ground = SIMD4<Float>(1.0, 0.98, 0.94, 0.4)     // ambient from below, back-light translucency
    var tile0 = SIMD4<Float>(1, 1, 0, 0)       // the draw's tile 0: shift factors, uls / ult (texels)
    var eye = SIMD4<Float>()                   // the camera (world)
    var strip = SIMD4<Float>()                 // a wall's understory: cut line t, ragged amplitude, darkening, -
    var prevEye = SIMD4<Float>()               // the camera 1/60 s earlier (the eye-facing clusters' previous corners)
}

/// What a frame's forest draws: per tree / wall draw, its uniforms and instance batches.
struct RHLEForestBatch {
    var species: RHLEForestSpecies
    var variant: Int, level: Int
    var firstInstance: Int, instanceCount: Int
}
struct RHLEForestDrawPlan {
    var uniforms: RHLEForestU
    var batches: [RHLEForestBatch]
    var wall: Bool
    var instances: Int
    /// A wall's layers behind its strip: their vertex records in the frame's layer buffers (first vertex, count).
    var layers: (first: Int, count: Int) = (0, 0)
    /// Model trees (RHLEForestModels): their batches in the frame's model instance buffer; a wall with them draws its strip as
    /// the understory at their feet.
    var modelBatches: [RHLETreeModelBatch] = []
    var understory = false
}
final class RHLEForestFrame {
    var plans: [Int: RHLEForestDrawPlan] = [:]
    /// Wall layers: RDLF vertex records, and the same with the positions 1/60 s earlier (the look's motion).
    var layerBuffer: MTLBuffer?, layerPreviousBuffer: MTLBuffer?
    var instanceBuffer: MTLBuffer?
    var modelInstanceBuffer: MTLBuffer?
    var instanceCount = 0
    var cpuMs = 0.0
}

/// The volumetric forest (owned by RHLERenderer): species, persistent wall joins, per-frame instances.
final class RHLEForest {
    let device: MTLDevice
    private var species: [UInt64: RHLEForestSpecies] = [:]
    private var instanceRing: [MTLBuffer] = []
    private var modelRing: [MTLBuffer] = []
    private var modelRingIndex = 0
    private var ringIndex = 0
    /// The model trees of the pack (RHLEForestModels), from `modelFolder` (its models/trees/); RUSH_TREE_MODELS=0: none.
    private(set) var modelLibrary: RHLETreeModelLibrary?
    var modelFolder: URL? {
        didSet {
            guard modelFolder != oldValue else { return }
            let off = ProcessInfo.processInfo.environment["RUSH_TREE_MODELS"] == "0"
            modelLibrary = off ? nil : modelFolder.flatMap { RHLETreeModelLibrary(folder: $0, device: device) }
            cache = nil
        }
    }
    /// Wall quads' sides away from the road (by quad seed), fixed when first seen; tree and strip palettes by texture key.
    var wallSides: [UInt64: Float] = [:]
    var palettes: [UInt64: RHLETreePalette?] = [:]
    lazy var modelSampler: MTLSamplerState = {
        let d = MTLSamplerDescriptor()
        d.minFilter = .linear; d.magFilter = .linear; d.mipFilter = .linear
        d.sAddressMode = .repeat; d.tAddressMode = .repeat
        d.maxAnisotropy = 8
        return device.makeSamplerState(descriptor: d)!
    }()
    lazy var whiteTexture: MTLTexture = {
        let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: 1, height: 1, mipmapped: false)
        let t = device.makeTexture(descriptor: d)!
        var white: UInt32 = 0xFFFF_FFFF
        t.replace(region: MTLRegionMake2D(0, 0, 1, 1), mipmapLevel: 0, withBytes: &white, bytesPerRow: 4)
        return t
    }()
    /// Wall ends that were seen joined to another wall quad (model corner, object): they never taper.
    private var joinedEnds = Set<SIMD4<Int32>>()
    /// Forest strip textures' canopy bands (texel rows), by key.
    private var wallBands: [UInt64: Float] = [:]
    private var wallTopsByKey: [UInt64: [Float]] = [:]
    private var cache: (frame: RHLEFrame, key: UInt64, result: RHLEForestFrame)?
    /// A wall column's model trees, kept in world space across frames: the game culls a strip on its own 4:3 view and swaps
    /// objects by distance, so a strip beside the view (still in the widescreen picture, its taller back rows above it) or one
    /// the camera is passing stops being drawn while its trees are still in sight. They are drawn whenever one of them is in a
    /// view (each view's frustum, as every model tree is tested), however long ago the game drew their strip; they are dropped when
    /// none of them has been in a view for `wallTreeLife` refreshes (3 s), when another column stands where they do (the strip drawn
    /// again, or as another object), or when the track changes.
    struct WallTree { let model: RHLETreeModel; let instance: RHLETreeModelInstance; let height: Float; let finest: Int }
    /// A column's trees and ends (a, b: x, z) where they were planted, and that view's place in the game's world (`space`: the frame's
    /// positions move with the eye, so kept trees are moved by how far it has gone).
    struct WallTreeColumn { var trees: [WallTree]; var inView: Int; let a: SIMD2<Float>, b: SIMD2<Float>; let space: RHLEFrameSpace }
    private var wallTreeColumns: [UInt64: WallTreeColumn] = [:]
    static let wallTreeLife = 180
    /// A wall column's key in the cache: its texture, its object and its foot's corners in model space (half units: exact and
    /// the same every frame, whatever the refresh's world positions round to).
    static func wallColumnKey(_ q: WallQuad, texture: UInt64, inverse: simd_float4x4, entry: Int64) -> UInt64 {
        let a = modelKey(q.bottom[0].gameWorld, inverse: inverse), b = modelKey(q.bottom[1].gameWorld, inverse: inverse)
        return RHLEForestRandom.hash([Int64(bitPattern: texture), entry] + [a.x, a.y, a.z, b.x, b.y, b.z].map { Int64($0) })
    }
    /// The sun (the look's venue) and the dither's frame number.
    var sunDirection = SIMD3<Float>(0.40, 0.70, 0.35)
    /// The track's paths (the host's gcb_track_path): the model trees keep off the road (RHLEForest.roadClearance), and a wall's
    /// trees stand on the side of its strip away from them.
    private(set) var trackPaths = RHLETrackPaths([])
    /// The views' eyes this refresh's vertices were drawn at (the host's draw-time interpolation between two frames: the eyes blended
    /// as the matrices are); nil: the frame's own (RHLEFrame.viewEyes).
    var shownEyes: [SIMD3<Float>]?
    /// Sets the track's paths (x, z polylines: the minimap's route first); kept as they are when they have not changed.
    func setTrackPaths(_ paths: [[SIMD2<Float>]]) {
        let p = RHLETrackPaths(paths)
        if p.signature != trackPaths.signature {
            trackPaths = p; wallSides = [:]
            wallTreeColumns = [:]   // another track: the kept trees stood on the last one
            if RHLEForest.debugModels {
                FileHandle.standardError.write(Data("[trees] track paths: \(paths.map { $0.count }) points, \(p.segmentCount) segments\n".utf8))
            }
        }
    }
    var sunColor = SIMD3<Float>(1.0, 0.85, 0.65)
    var frameNumber = 0
    private var overlayFrame = -1, overlayPass = 0

    /// The last prepare's cost: CPU ms, tree instances, triangles added (trees and wall layers) (RUSH_LOOK_TIMES).
    private(set) var lastCost: (cpuMs: Double, instances: Int, triangles: Int) = (0, 0, 0)
    /// The replacement image of a texture key (the texture cache's pack / resources lookup), set by the renderer.
    var replacement: (UInt64) -> URL? = { _ in nil }

    init(device: MTLDevice) { self.device = device }

    /// A point's place across a card-like width: its distance from the trunk times a triangle wave of its angle about it.
    static func unwrap(_ p: SIMD3<Float>) -> Float {
        let rho = simd_length(SIMD2(p.x, p.z))
        return rho * (2 / .pi) * asin(sin(atan2(p.z, p.x)))
    }

    /// RUSH_TREE_DEBUG=1: each model tree's model, level, height and screen place (stderr).
    static let debugModels = ProcessInfo.processInfo.environment["RUSH_TREE_DEBUG"] == "1"
    /// RUSH_TREE_OVERLAY=DIR (dev): each prepared frame's draws (clip matrix, placement), model tree feet and the track's paths
    /// written to DIR/overlay_<frame>.txt, for tools that project them onto that frame's screenshot (RUSH_TREE_OVERLAY_FROM / _TO:
    /// the frames written).
    static let overlayDir = ProcessInfo.processInfo.environment["RUSH_TREE_OVERLAY"]
    static let overlayFrames = (Int(ProcessInfo.processInfo.environment["RUSH_TREE_OVERLAY_FROM"] ?? "") ?? 0)...(Int(ProcessInfo.processInfo.environment["RUSH_TREE_OVERLAY_TO"] ?? "") ?? Int.max)
    /// RUSH_TREE_TRACK=1 (dev): each model tree offered (source, model, game-world foot, height, verdict) and each forest draw's view and
    /// clip map, per prepare (tools that follow trees across frames: one that vanishes while its place is still in view).
    static let trackTrees = ProcessInfo.processInfo.environment["RUSH_TREE_TRACK"] == "1"
    /// RUSH_TREE_FORCE=ID (dev): every mapped game tree drawn as that model (the trunk close-up sheet).
    static let forcedModel = ProcessInfo.processInfo.environment["RUSH_TREE_FORCE"]
    /// RUSH_TREE_DEBUG=1: the frame's cut-out textures outside the catalog (key, size, opaque share, mean opaque colour), to find
    /// tree textures it does not know yet.
    static func listCutOutTextures(_ f: RHLEFrame) {
        var seen = Set<UInt64>()
        for d in f.draws where d.kind == 0 {
            guard let i = d.tex.first, i >= 0, i < f.textures.count else { continue }
            let info = f.textures[i]
            guard !seen.contains(info.key), RHLEForestCatalog.trees[info.key] == nil, RHLEForestCatalog.walls[info.key] == nil,
                  let px = f.decodedPixels(i), px.count >= info.w * info.h * 4 else { continue }
            seen.insert(info.key)
            var n = 0, sum = SIMD3<Float>()
            for k in 0..<(info.w * info.h) where px[k * 4 + 3] >= 128 { n += 1; sum += SIMD3(Float(px[k * 4]), Float(px[k * 4 + 1]), Float(px[k * 4 + 2])) }
            let opaque = Float(n) / Float(info.w * info.h)
            guard opaque > 0.2, opaque < 0.8 else { continue }
            let m = sum / Float(max(1, n)) / 255
            FileHandle.standardError.write(Data(String(format: "[trees] cut-out %016llX %dx%d opaque %.2f mean %.2f %.2f %.2f\n",
                                                       info.key, info.w, info.h, opaque, m.x, m.y, m.z).utf8))
        }
    }
    /// How far past its widest vertex a tree's leaves reach into the view when the eye is beside them (their cards' size, the near
    /// plane): the eye-inside dissolve starts there.
    static let leafReach: Float = 1.1
    static let lodNear: Float = 0.11, lodFar: Float = 0.035, lodBand: Float = 1.3

    // MARK: species

    func treeSpecies(_ key: UInt64, shape: RHLEForestCatalog.Shape, frame f: RHLEFrame, texture i: Int) -> RHLEForestSpecies? {
        if let s = species[key] { return s }
        let info = f.textures[i]
        var sil: RHLETreeSilhouette
        // the replacement art's own alpha when there is a larger one (the pack's Dreamcast / arcade trees: trunks and limbs)
        if let url = replacement(key), let img = RHLEImage.loadPNG(url), img.w > info.w, img.w * info.h == img.h * info.w {
            sil = RHLETreeSilhouette(rgba: Data(img.rgba), width: img.w, height: img.h, scale: Float(img.w) / Float(info.w))
        } else {
            guard let px = f.decodedPixels(i), px.count >= info.w * info.h * 4 else { return nil }
            sil = RHLETreeSilhouette(rgba: px, width: info.w, height: info.h)
        }
        let low = sil.canopyBottom + (sil.canopyTop - sil.canopyBottom) * 0.08, high = max(low, sil.canopyTop - 0.5)
        let bark = max(0.5, sil.canopyBottom - 0.5)
        let sp = RHLEForestSpecies(device: device, shape: shape, silhouette: sil, seed: key, texel: { p, trunk in
            // round the tree: the angle about the trunk as a triangle wave across the canopy's width at that radius (even density,
            // no seam), the height as it is; foliage stays in the canopy's rows
            var u = RHLEForest.unwrap(p)
            if !trunk {   // foliage keeps off the trunk's column (its texels are bark in the canopy's lower rows)
                let clear = min(4, sil.radius(at: min(high, max(low, p.y))) * 0.4)
                if abs(u) < clear { u = (u < 0 ? -1 : 1) * (clear + abs(u) * 0.5) }
            }
            // bark: the trunk's own column, from its rows below the canopy
            if trunk { return SIMD2(sil.trunkS + u * 0.4, min(bark, p.y)) }
            return SIMD2(sil.trunkS + u, min(high, max(low, p.y)))
        })
        species[key] = sp
        return sp
    }

    // MARK: per frame

    /// The world -> framebuffer clip map of a call, fitted by least squares from its vertices (`input` world positions to
    /// `output` clip positions); nil when the call's vertices do not fit one projection.
    static func fitClip(_ f: RHLEFrame, call: Int, input: UnsafeRawBufferPointer, output: UnsafeRawBufferPointer) -> simd_float4x4? {
        let c = f.calls[call]
        var ata = [Double](repeating: 0, count: 16)
        var atb = [[Double]](repeating: [Double](repeating: 0, count: 4), count: 4)
        var n = 0
        var samples: [(SIMD3<Float>, SIMD4<Float>)] = []
        for di in c.firstDraw..<min(c.firstDraw + c.drawCount, f.draws.count) {
            let d = f.draws[di]
            guard d.kind == 0, d.n > 0, d.first + d.n <= f.vertexCount else { continue }
            for v in stride(from: d.first, to: d.first + d.n, by: max(1, d.n / 24)) {
                let p = input.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                let q = output.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                let x = [Double(p[6]), Double(p[7]), Double(p[8]), 1.0]
                let y = [Double(q[0]), Double(q[1]), Double(q[2]), Double(q[3])]
                for a in 0..<4 { for b in 0..<4 { ata[a * 4 + b] += x[a] * x[b] }; for r in 0..<4 { atb[r][a] += x[a] * y[r] } }
                n += 1
                if samples.count < 64 { samples.append((SIMD3(p[6], p[7], p[8]), SIMD4(q[0], q[1], q[2], q[3]))) }
            }
        }
        guard n >= 8 else { return nil }
        func solve(_ A0: [Double], _ b0: [Double]) -> [Double]? {
            var A = A0, b = b0
            for col in 0..<4 {
                var piv = col
                for r in col..<4 where abs(A[r * 4 + col]) > abs(A[piv * 4 + col]) { piv = r }
                guard abs(A[piv * 4 + col]) > 1e-9 * max(1, abs(A[0])) else { return nil }
                if piv != col { for k in 0..<4 { A.swapAt(col * 4 + k, piv * 4 + k) }; b.swapAt(col, piv) }
                for r in 0..<4 where r != col {
                    let k = A[r * 4 + col] / A[col * 4 + col]
                    for j in 0..<4 { A[r * 4 + j] -= k * A[col * 4 + j] }
                    b[r] -= k * b[col]
                }
            }
            return (0..<4).map { b[$0] / A[$0 * 4 + $0] }
        }
        var rows: [SIMD4<Float>] = []
        for r in 0..<4 {
            guard let m = solve(ata, atb[r]) else { return nil }
            rows.append(SIMD4(Float(m[0]), Float(m[1]), Float(m[2]), Float(m[3])))
        }
        let M = simd_float4x4(rows: rows)
        // it must give the vertices' own positions
        for (w, clip) in samples where simd_length(M * SIMD4(w, 1) - clip) > 0.05 * max(1, abs(clip.w)) { return nil }
        return M
    }

    /// Whether `m` maps every vertex of the call's triangle draws (world) to its clip position.
    static func clipFits(_ f: RHLEFrame, call: Int, _ m: simd_float4x4, input: UnsafeRawBufferPointer, output: UnsafeRawBufferPointer) -> Bool {
        let c = f.calls[call]
        var n = 0
        for di in c.firstDraw..<min(c.firstDraw + c.drawCount, f.draws.count) {
            let d = f.draws[di]
            guard d.kind == 0, d.n > 0, d.first + d.n <= f.vertexCount else { continue }
            for v in d.first..<(d.first + d.n) {
                let p = input.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                let q = output.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                let clip = SIMD4(q[0], q[1], q[2], q[3])
                if simd_length(m * SIMD4(p[6], p[7], p[8], 1) - clip) > 0.05 * max(1, abs(clip.w)) { return false }
                n += 1
            }
        }
        return n >= 3
    }

    /// The model-space position (the call's model -> world inverted) of a world point of the game frame's own vertices, in
    /// half units: the game's model coordinates are whole or half numbers, so this is exact and stable frame to frame.
    static func modelKey(_ world: SIMD3<Float>, inverse: simd_float4x4) -> SIMD3<Int32> {
        let m = inverse * SIMD4(world, 1)
        return SIMD3(Int32((m.x * 2).rounded()), Int32((m.y * 2).rounded()), Int32((m.z * 2).rounded()))
    }

    struct Vertex { var world: SIMD3<Float>, gameWorld: SIMD3<Float>, st: SIMD2<Float>, rgba: SIMD4<Float> }

    /// The trees and walls of the draws `filter` lets through. `vertices`: this refresh's records; `previous`: the same 1/60 s
    /// earlier (the look's motion) or nil.
    func prepare(_ f: RHLEFrame, vertices: Data, previous: Data?, filter: ((Int) -> Bool)?, placement: (Int) -> (Float, Float)) -> RHLEForestFrame? {
        if RHLEForest.debugModels {
            RHLEForest.listCutOutTextures(f)
            for (i, d) in f.draws.enumerated() where d.kind == 0 && d.n >= 3 && RHLEForestCatalog.kind(of: d, frame: f) == nil {
                for (k, ti) in d.tex.enumerated() where ti >= 0 && ti < f.textures.count && (RHLEForestCatalog.walls[f.textures[ti].key] != nil || RHLEForestCatalog.trees[f.textures[ti].key] != nil) {
                    FileHandle.standardError.write(Data(String(format: "[trees] missed draw %d tile %d key %016llX texTile %d tex %@\n", i, k, f.textures[ti].key, d.texTile, d.tex.map { String($0) }.joined(separator: ",")).utf8))
                }
            }
        }
        var candidates: [(Int, RHLEForestCatalog.Kind)] = []
        for (i, d) in f.draws.enumerated() where d.call >= 0 && d.call < f.calls.count {
            if let flt = filter, !flt(i) { continue }
            if let k = RHLEForestCatalog.kind(of: d, frame: f), d.first + d.n <= f.vertexCount { candidates.append((i, k)) }
        }
        guard !candidates.isEmpty, vertices.count >= f.vertexCount * RHLEFrame.vertexStride else { return nil }
        // the same frame and vertices as the last pass (shadow, then scene): the same instances
        var key = UInt64(candidates.count) &* 31 &+ UInt64(previous?.count ?? 0)
        vertices.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            let w = raw.bindMemory(to: UInt32.self)
            for (i, _) in candidates {
                let d = f.draws[i]
                for v in stride(from: d.first, to: d.first + d.n, by: max(1, d.n / 4)) { key = (key ^ UInt64(w[v * 10] ^ (w[v * 10 + 6] << 1))) &* 0x100000001B3 }
            }
        }
        if let c = cache, c.frame === f, c.key == key { return c.result }
        if RHLEForest.trackTrees { FileHandle.standardError.write(Data("[track] prepare \(frameNumber) filter \(filter == nil ? 0 : 1)\n".utf8)) }
        let t0 = CFAbsoluteTimeGetCurrent()
        let out = RHLEForestFrame()
        var debugCounts = (offered: 0, offScreen: 0, atEye: 0, onRoad: 0, backdrop: 0)
        var debugEye = SIMD3<Float>()
        let overlay = RHLEForest.overlayDir != nil && RHLEForest.overlayFrames.contains(frameNumber)
        var overlayLines: [String] = []
        var instances: [RHLETreeInstance] = []
        var modelInstances: [RHLETreeModelInstance] = []
        var layerRecords = Data(), layerPrevious = Data()
        let sun = simd_normalize(sunDirection)
        let tint = sunColor / max(sunColor.x, max(sunColor.y, sunColor.z))
        vertices.withUnsafeBytes { (cur: UnsafeRawBufferPointer) in
            f.vertexData.withUnsafeBytes { (game: UnsafeRawBufferPointer) in
                let prevBytes = previous.flatMap { $0.count >= f.vertexCount * RHLEFrame.vertexStride ? $0 : nil }
                var clips: [Int: (simd_float4x4, simd_float4x4?)?] = [:]
                var ownFits: [Int: simd_float4x4?] = [:]   // calls' own fits (the fallback's search)
                func clip(_ call: Int) -> (simd_float4x4, simd_float4x4?)? {
                    if let c = clips[call] { return c }
                    var r: (simd_float4x4, simd_float4x4?)? = nil
                    if let m = RHLEForest.fitClip(f, call: call, input: cur, output: cur) {
                        let p = prevBytes.flatMap { pb in pb.withUnsafeBytes { RHLEForest.fitClip(f, call: call, input: cur, output: $0) } }
                        r = (m, p)
                    } else {
                        // too few vertices, or one plane (a lone wall quad or card): its world -> clip map is not determined by
                        // its own vertices. World positions share one camera per view, so a nearby call's map that gives this
                        // call's vertices exactly is its map.
                        let near = (1..<max(2, f.calls.count)).flatMap { k in [call - k, call + k] }.filter { $0 >= 0 && $0 < f.calls.count }
                        for other in near {
                            if ownFits[other] == nil { ownFits[other] = RHLEForest.fitClip(f, call: other, input: cur, output: cur) }
                            guard let m = ownFits[other]!,
                                  RHLEForest.clipFits(f, call: call, m, input: cur, output: cur) else { continue }
                            let p = prevBytes.flatMap { pb in pb.withUnsafeBytes { o -> simd_float4x4? in
                                guard let pm = RHLEForest.fitClip(f, call: other, input: cur, output: o),
                                      RHLEForest.clipFits(f, call: call, pm, input: cur, output: o) else { return nil }
                                return pm
                            } }
                            r = (m, p)
                            break
                        }
                    }
                    clips[call] = r
                    return r
                }
                func vertex(_ v: Int) -> Vertex {
                    let p = cur.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                    let g = game.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                    let c = cur.baseAddress!.advanced(by: v * RHLEFrame.vertexStride + 36).assumingMemoryBound(to: UInt8.self)
                    return Vertex(world: SIMD3(p[6], p[7], p[8]), gameWorld: SIMD3(g[6], g[7], g[8]), st: SIMD2(p[4], p[5]),
                                  rgba: SIMD4(Float(c[0]), Float(c[1]), Float(c[2]), Float(c[3])) / 255)
                }
                // every wall draw's quads first: a wall's trees stand on its columns (bands of t stacked into one), and an end
                // joined to a quad of another draw is no open end
                func texelMap(_ d: RHLEDraw) -> (SIMD2<Float>) -> SIMD2<Float> {
                    let tile = d.tiles.first
                    let shift = SIMD2<Float>(tile.map { RHLERenderer.shiftFactor($0.shifts) } ?? 1, tile.map { RHLERenderer.shiftFactor($0.shiftt) } ?? 1)
                    let origin = SIMD2<Float>(Float(tile?.uls ?? 0) / 4, Float(tile?.ult ?? 0) / 4)
                    return { st in st * shift - origin + 0.5 }
                }
                var wallQuadsOf: [Int: [WallQuad]] = [:]
                for (i, kind) in candidates {
                    guard case .wall = kind else { continue }
                    let d = f.draws[i]
                    let tris = stride(from: d.first, to: d.first + d.n - 2, by: 3).map { [vertex($0), vertex($0 + 1), vertex($0 + 2)] }
                    wallQuadsOf[i] = RHLEForest.wallQuads(tris, texel: texelMap(d))
                }
                let wallColumns = RHLEForest.wallColumns(wallQuadsOf.keys.sorted().flatMap { wallQuadsOf[$0]! })
                // the columns drawn this frame (their cache keys) and the cached ones that are not: those are drawn with the first
                // forest draw's plan, unless a column of this frame stands where they do
                var drawnColumns = Set<UInt64>()
                // each call's view: the frame's viewports in the order its calls first set them (render_view draws the views in order)
                var viewports: [SIMD4<Int16>] = []
                let callViews: [Int] = f.calls.map { c in
                    if let k = viewports.firstIndex(of: c.vpTrans) { return k }
                    viewports.append(c.vpTrans); return viewports.count - 1
                }
                func space(_ call: Int) -> RHLEFrameSpace? { RHLEFrameSpace(f, view: f.viewEyes.count == 1 ? 0 : callViews[call], eyes: shownEyes) }
                func callEntry(_ call: Int) -> Int64 {
                    Int64(f.objects.indices.contains(f.calls[call].objectIndex) ? Int(f.objects[f.calls[call].objectIndex].entry) : 0)
                }
                for (di, qs) in wallQuadsOf {
                    let d = f.draws[di], tex = f.textures[d.tex[0]].key
                    for c in RHLEForest.wallColumns(qs, among: wallColumns) {
                        drawnColumns.insert(RHLEForest.wallColumnKey(c, texture: tex, inverse: f.calls[d.call].mv.inverse, entry: callEntry(d.call)))
                    }
                }
                let segments = wallColumns.map { (SIMD2($0.bottom[0].world.x, $0.bottom[0].world.z), SIMD2($0.bottom[1].world.x, $0.bottom[1].world.z)) }
                func covered(_ c: WallTreeColumn, in here: RHLEFrameSpace) -> Bool {
                    func moved(_ p: SIMD2<Float>) -> SIMD2<Float> { let q = here.frame(c.space.game(SIMD3(p.x, 0, p.y))); return SIMD2(q.x, q.z) }
                    let a = moved(c.a), b = moved(c.b)
                    let mid = (a + b) / 2, reach = max(1, simd_distance(a, b) * 0.25)
                    return segments.contains { s in
                        let d = s.1 - s.0, t = simd_dot(d, d) > 1e-6 ? min(1, max(0, simd_dot(mid - s.0, d) / simd_dot(d, d))) : 0
                        return simd_distance(s.0 + d * t, mid) < reach
                    }
                }
                wallTreeColumns = wallTreeColumns.filter { frameNumber - $0.value.inView <= RHLEForest.wallTreeLife || drawnColumns.contains($0.key) }
                // (a pass that draws only some of the frame's draws and none of its walls, e.g. the reflections', takes none)
                let orphans = modelLibrary == nil || (filter != nil && wallQuadsOf.isEmpty) ? [] : wallTreeColumns.filter { !drawnColumns.contains($0.key) }.sorted { $0.key < $1.key }
                var orphanViews = Set<Int>()   // the views whose first planned draw has offered the kept trees
                if RHLEForest.debugModels {
                    FileHandle.standardError.write(Data(String(format: "[trees] cache frame %d columns %d drawn %d cached %d orphans %d (%d trees)\n", frameNumber, wallColumns.count,
                        drawnColumns.count, wallTreeColumns.count, orphans.count, orphans.reduce(0) { $0 + $1.value.trees.count }).utf8))
                }
                for (i, kind) in candidates {
                    let d = f.draws[i]
                    guard let (M, P) = clip(d.call), let cam = RHLECamera(projection: M) else { continue }
                    let tile = d.tiles.first
                    let shift = SIMD2<Float>(tile.map { RHLERenderer.shiftFactor($0.shifts) } ?? 1, tile.map { RHLERenderer.shiftFactor($0.shiftt) } ?? 1)
                    let origin = SIMD2<Float>(Float(tile?.uls ?? 0) / 4, Float(tile?.ult ?? 0) / 4)
                    var u = RHLEForestU()
                    u.clip = M
                    if let p = P { u.prevClip = p; u.xform.z = 1 } else { u.prevClip = M }
                    u.prevEye = SIMD4((P.flatMap { RHLECamera(projection: $0) } ?? cam).eye, 0)
                    let place = placement(i)
                    u.xform.x = place.0; u.xform.y = place.1; u.xform.w = Float(frameNumber % 1024)
                    u.sun = SIMD4(sun, 0.75)
                    u.sunTint = SIMD4(simd_mix(SIMD3<Float>(repeating: 1), tint, SIMD3(repeating: 0.6)), 0.45)
                    u.tile0 = SIMD4(shift.x, shift.y, origin.x, origin.y)
                    u.eye = SIMD4(cam.eye, 0)
                    debugEye = cam.eye
                    if overlay {
                        let m = (0..<4).flatMap { c in (0..<4).map { r in M[c][r] } }
                        let inv = f.calls[d.call].mv.inverse, origin = inv * SIMD4<Float>(0, 0, 0, 1)
                        let name = f.objects.indices.contains(f.calls[d.call].objectIndex) ? f.objects[f.calls[d.call].objectIndex].name : "-"
                        overlayLines.append(String(format: "draw %d call %d key %016llX kind %@ place %.5f %.5f eye %.1f %.1f %.1f object %@ modelOrigin %.1f %.1f %.1f clip %@", i, d.call, f.textures[d.tex[0]].key,
                            { if case .wall = kind { return "wall" } else { return "tree" } }(), place.0, place.1, cam.eye.x, cam.eye.y, cam.eye.z, name, origin.x, origin.y, origin.z,
                            m.map { String($0) }.joined(separator: " ")))
                    }
                    let tris = stride(from: d.first, to: d.first + d.n - 2, by: 3).map { [vertex($0), vertex($0 + 1), vertex($0 + 2)] }
                    let inverse = f.calls[d.call].mv.inverse
                    let here = space(d.call)
                    if RHLEForest.trackTrees, let h = here {
                        let m = (0..<4).flatMap { c in (0..<4).map { r in M[c][r] } }.map { String($0) }.joined(separator: " ")
                        FileHandle.standardError.write(Data(String(format: "[track] draw %d view %d eye %.2f %.2f %.2f xsign %.0f clip %@\n", i, f.viewEyes.count == 1 ? 0 : callViews[d.call], h.eye.x, h.eye.y, h.eye.z, h.xSign, m).utf8))
                    }
                    let paths = RHLETrackPathsInView(paths: trackPaths, space: here)
                    let entry = Int64(f.objects.indices.contains(f.calls[d.call].objectIndex) ? Int(f.objects[f.calls[d.call].objectIndex].entry) : 0)
                    var list: [(RHLEForestSpecies, Int, Int, RHLETreeInstance)] = []   // species, variant, level, instance
                    let ti = d.tex[0]
                    let texW = Float(f.textures[ti].w)
                    func texel(_ st: SIMD2<Float>) -> SIMD2<Float> { st * shift - origin + 0.5 }
                    func lodSize(_ base: SIMD3<Float>, height: Float) -> Float {
                        let w = simd_dot(SIMD4(M.columns.0.w, M.columns.1.w, M.columns.2.w, M.columns.3.w), SIMD4(base, 1))
                        let yScale = simd_length(SIMD3(M.columns.0.y, M.columns.1.y, M.columns.2.y))
                        return height * yScale / max(1, w) / 2
                    }
                    func add(_ sp: RHLEForestSpecies, seed: UInt64, instance: RHLETreeInstance, height: Float) {
                        let size = lodSize(SIMD3(instance.base.x, instance.base.y, instance.base.z), height: height)
                        let variant = Int(seed % UInt64(RHLETreeMeshBuilder.variants))
                        // levels by screen height; just above each switch the finer level dissolves into the coarser one (a
                        // dither: the finer keeps the pixels whose hash is under `fade`, the coarser the others)
                        var level = 2
                        if size > RHLEForest.lodNear { level = 0 } else if size > RHLEForest.lodFar { level = 1 }
                        var fade: Float = 1
                        if level < 2 {
                            let x = log(size / (level == 0 ? RHLEForest.lodNear : RHLEForest.lodFar)) / log(RHLEForest.lodBand)
                            if x < 1 { fade = max(0, x) }
                        }
                        var a = instance; a.axisX.w = fade; list.append((sp, variant, level, a))
                        if fade < 1 { var b = instance; b.axisX.w = fade + 2; list.append((sp, variant, level + 1, b)) }
                    }
                    var modelList: [(RHLETreeModel, Int, RHLETreeModelInstance, Bool)] = []   // model, level, instance, casts a shadow
                    let yScale = simd_length(SIMD3(M.columns.0.y, M.columns.1.y, M.columns.2.y))
                    // `finest`: the finest level the tree may take (a wall's back rows: never LOD0, they stand behind others)
                    @discardableResult
                    func addModel(_ m: RHLETreeModel, _ t: RHLETreeModelInstance, height: Float, finest: Int = 0, source: String = "card", planted: Bool = false) -> ModelVerdict {
                        debugCounts.offered += 1
                        var verdict = "drawn"
                        defer {
                            if RHLEForest.trackTrees, let h = here {
                                let g = h.game(SIMD3(t.base.x, t.base.y, t.base.z))
                                FileHandle.standardError.write(Data(String(format: "[track] tree %@ %@ %.1f %.1f %.1f %.1f %@\n", source, m.id, g.x, g.y, g.z, height / RHLEFrameSpace.scale, verdict).utf8))
                            }
                            if overlay {
                                let path = paths.nearest(SIMD2(t.base.x, t.base.z), reach: 20000)?.distance ?? -1
                                overlayLines.append(String(format: "tree draw %d source %@ model %@ base %.1f %.1f %.1f up %.1f %.1f %.1f path %.0f %@", i, source, m.id,
                                    t.base.x, t.base.y, t.base.z, t.axisY.x, t.axisY.y, t.axisY.z, path, verdict))
                            }
                        }
                        // off screen (the game's view, a margin for the shadows and the widescreen placement): not drawn
                        let mid = SIMD3(t.base.x, t.base.y, t.base.z) + SIMD3(t.axisY.x, t.axisY.y, t.axisY.z) * 0.5
                        let c = M * SIMD4(mid, 1)
                        let reach = height * 0.8 * yScale
                        if c.w + reach < 0 || c.x - reach > c.w * 1.6 || c.x + reach < -c.w * 1.6 || c.y - reach > c.w * 1.3 || c.y + reach < -c.w * 1.3 { debugCounts.offScreen += 1; verdict = "offscreen"; return .offScreen }
                        let size = lodSize(SIMD3(t.base.x, t.base.y, t.base.z), height: height)
                        var level = 2
                        if size > RHLEForest.modelNear { level = 0 } else if size > RHLEForest.modelFar { level = 1 }
                        level = max(level, finest)
                        var fade: Float = 1
                        if level < 2 {
                            let x = log(size / (level == 0 ? RHLEForest.modelNear : RHLEForest.modelFar)) / log(RHLEForest.lodBand)
                            if x < 1 { fade = max(0, x) }
                        }
                        if RHLEForest.debugModels {
                            let top = M * SIMD4(SIMD3(t.base.x, t.base.y, t.base.z) + SIMD3(t.axisY.x, t.axisY.y, t.axisY.z), 1)
                            let foot = M * SIMD4(SIMD3(t.base.x, t.base.y, t.base.z), 1)
                            let path = paths.nearest(SIMD2(t.base.x, t.base.z), reach: 8000)?.distance ?? -1
                            FileHandle.standardError.write(Data(String(format: "[trees] %@ key %016llX level %d height %.0f foot %.2f,%.2f top %.2f,%.2f target %.2f %.2f %.2f path %.0f\n",
                                m.id, f.textures[ti].key, level, height, foot.x / foot.w, foot.y / foot.w, top.x / top.w, top.y / top.w,
                                t.foliage.x, t.foliage.y, t.foliage.z, path).utf8))
                        }
                        // a tree the camera passes through (the eye inside its crown or trunk: the game's card was beside the view or
                        // off it, e.g. the attract demo's low flyby) dissolves away from the reach of its outermost leaves (and the near
                        // plane's) in to its crown radius; any tree the eye is not inside stays whole
                        let scale = simd_length(SIMD3(t.axisX.x, t.axisX.y, t.axisX.z))
                        let crown = m.crownRadius * scale, leafEdge = max(crown * 1.2, m.radius * scale * RHLEForest.leafReach)
                        let toEye = SIMD2(cam.eye.x - t.base.x, cam.eye.z - t.base.z)
                        let up = SIMD3(t.axisY.x, t.axisY.y, t.axisY.z), eyeHeight = simd_dot(cam.eye - SIMD3(t.base.x, t.base.y, t.base.z), up) / max(1e-3, simd_dot(up, up))
                        let clearance = eyeHeight < -0.05 || eyeHeight > 1.05 ? Float(1) : (simd_length(toEye) - crown) / (leafEdge - crown)
                        if clearance <= 0 { debugCounts.atEye += 1; verdict = "ateye"; return .atEye }
                        // off the road (no foot within roadClearance of the track's paths), and not past backdropDistance (a
                        // backdrop strip's trees: nothing is drawn between the road and their feet, so they would stand on it)
                        // (planted trees only: a wall's rows and the kept ones; a game tree's model stands where the game's card does)
                        if planted && !RHLEForest.besideTrack(SIMD2(t.base.x, t.base.z), paths) {
                            verdict = "offtrack"
                            if RHLEForest.debugModels {
                                if paths.nearest(SIMD2(t.base.x, t.base.z), reach: RHLEForest.roadClearance) != nil { debugCounts.onRoad += 1 } else { debugCounts.backdrop += 1 }
                            }
                            return .offTrack
                        }
                        // shadows from the meshes whose shadow comes within modelShadowRadius of the camera only
                        let casts = level < 2 && RHLEForest.shadowNearEye(base: SIMD3(t.base.x, t.base.y, t.base.z), up: up, sun: sun, eye: cam.eye)
                        if clearance < 1 {
                            var a = t; a.axisX.w = clearance * fade; modelList.append((m, level, a, casts))
                            return .dissolving
                        }
                        var a = t; a.axisX.w = fade; modelList.append((m, level, a, casts))
                        if fade < 1 { var b = t; b.axisX.w = fade + 2; modelList.append((m, level + 1, b, casts && level + 1 < 2)) }
                        return .drawn
                    }
                    let modelIds: [String] = {
                        guard let lib = modelLibrary else { return [] }
                        if case .wall = kind { return lib.walls[f.textures[ti].key] ?? [] }
                        guard let ids = lib.trees[f.textures[ti].key] else { return [] }
                        return RHLEForest.forcedModel.map { [$0] } ?? ids
                    }()
                    switch kind {
                    case .tree(let shape):
                        guard let sp = treeSpecies(f.textures[ti].key, shape: shape, frame: f, texture: ti) else { continue }
                        let sil = sp.silhouette
                        // each triangle's texel -> world map (a card's two triangles give the same one), the card's trunk at the ground
                        struct Card {
                            var base: SIMD3<Float>, model: SIMD3<Int32>, ts: SIMD3<Float>, tt: SIMD3<Float>, bottom: SIMD4<Float>, top: SIMD4<Float>
                            var corners: [SIMD4<Float>?] = [nil, nil, nil, nil]   // bottom left, bottom right, top left, top right
                        }
                        let texH = Float(f.textures[ti].h)
                        func cornerIndex(_ v: Vertex) -> Int { let t = texel(v.st); return (t.x < texW / 2 ? 0 : 1) + (t.y < texH / 2 ? 0 : 2) }
                        var cards: [Card] = []
                        for tri in tris {
                            let a = texel(tri[0].st), b = texel(tri[1].st), c = texel(tri[2].st)
                            let e1 = b - a, e2 = c - a
                            let det = e1.x * e2.y - e1.y * e2.x
                            guard abs(det) > 1e-3 else { continue }
                            func map(_ w: (Vertex) -> SIMD3<Float>) -> (SIMD3<Float>, SIMD3<Float>, SIMD3<Float>) {
                                let w1 = w(tri[1]) - w(tri[0]), w2 = w(tri[2]) - w(tri[0])
                                let ts = (w1 * e2.y - w2 * e1.y) / det, tt = (w2 * e1.x - w1 * e2.x) / det
                                return (w(tri[0]) - ts * a.x - tt * a.y, ts, tt)
                            }
                            let (o, ts, tt) = map { $0.world }
                            let (go, gts, _) = map { $0.gameWorld }
                            guard simd_length(tt) > 1e-3, simd_length(ts) > 1e-3 else { continue }
                            let base = o + ts * sil.trunkS
                            if let k = cards.firstIndex(where: { simd_distance($0.base, base) < 1 }) {   // the card's other triangle
                                for v in tri { cards[k].corners[cornerIndex(v)] = v.rgba }
                                continue
                            }
                            let sorted = tri.sorted { texel($0.st).y < texel($1.st).y }
                            var card = Card(base: base, model: RHLEForest.modelKey(go + gts * sil.trunkS, inverse: inverse), ts: ts, tt: tt,
                                            bottom: sorted.first!.rgba, top: sorted.last!.rgba)
                            for v in tri { card.corners[cornerIndex(v)] = v.rgba }
                            cards.append(card)
                        }
                        // trees: cards whose trunks meet; the canonical card (smallest model position) places it
                        var used = [Bool](repeating: false, count: cards.count)
                        for k in cards.indices where !used[k] {
                            let halfWidth = simd_length(cards[k].ts) * texW / 2
                            var group = [k]
                            used[k] = true
                            for m in cards.indices where !used[m] {
                                let dd = cards[m].base - cards[k].base
                                if simd_length(SIMD2(dd.x, dd.z)) < halfWidth * 0.3 { group.append(m); used[m] = true }
                            }
                            func before(_ a: Card, _ b: Card) -> Bool {
                                if a.model.x != b.model.x { return a.model.x < b.model.x }
                                if a.model.y != b.model.y { return a.model.y < b.model.y }
                                return a.model.z < b.model.z
                            }
                            var c = group.map { cards[$0] }.min(by: before)!
                            // a pine's trunk: where the cards' trunks are, on average (the game's cards cross a little off the trunk);
                            // a leafy tree's cards each stand where the game's do
                            if shape == .pine { c.base = group.map { cards[$0].base }.reduce(SIMD3<Float>(), +) / Float(group.count) }
                            let seed = RHLEForestRandom.hash([entry, Int64(c.model.x), Int64(c.model.y), Int64(c.model.z), Int64(bitPattern: f.textures[ti].key)])
                            var rng = RHLEForestRandom(seed)
                            // the tree's axes are the canonical card's: x along its s, z along its normal (the art is projected
                            // along the cards' normals, fixed in the world)
                            let hs = shape == .pine ? rng.range(0.97, 1.03) : 1   // a leafy tree is its cards: their size exactly
                            let across = SIMD3(c.ts.x, 0, c.ts.z)
                            // a leafy tree's second game card: its s direction's angle from the canonical card's (a lone card: square)
                            var secondAngle: Float = .pi / 2
                            let nx = simd_normalize(across), nz = SIMD3(-nx.z, 0, nx.x)
                            var best: Float = 0, second = c
                            for m in group {
                                let ts = cards[m].ts
                                let a = atan2(simd_dot(ts, nz), simd_dot(ts, nx))
                                if abs(sin(a)) > best + 1e-3 { best = abs(sin(a)); secondAngle = a; second = cards[m] }
                            }
                            // the cards' corner colours (a corner no triangle reached: the mean of the others)
                            func packed(_ card: Card) -> SIMD4<UInt32> {
                                let known = card.corners.compactMap { $0 }
                                let mean = known.isEmpty ? card.bottom : known.reduce(SIMD4<Float>(), +) / Float(known.count)
                                func pack(_ v: SIMD4<Float>) -> UInt32 {
                                    let b = simd_clamp(v * 255, SIMD4(repeating: 0), SIMD4(repeating: 255))
                                    return UInt32(b.x.rounded()) | UInt32(b.y.rounded()) << 8 | UInt32(b.z.rounded()) << 16 | UInt32(b.w.rounded()) << 24
                                }
                                return SIMD4(pack(card.corners[0] ?? mean), pack(card.corners[1] ?? mean), pack(card.corners[2] ?? mean), pack(card.corners[3] ?? mean))
                            }
                            if let lib = modelLibrary, !modelIds.isEmpty,
                               let pal = palette(f.textures[ti].key, frame: f, texture: ti, band: nil) {
                                // a model tree at the cards' trunk: the art's canopy height, its canopy width, a seeded model and turn
                                let foot = group.map { cards[$0].base }.reduce(SIMD3<Float>(), +) / Float(group.count)
                                let m = lib.model(modelIds[Int(rng.next() % UInt64(modelIds.count))])
                                if RHLEForest.debugModels {
                                    for k in group {
                                        let cd = cards[k], p = M * SIMD4(cd.base, 1), d = cd.base - c.base
                                        let ang = atan2(simd_dot(cd.ts, nz), simd_dot(cd.ts, nx)) * 180 / .pi
                                        let mid = cd.base + cd.tt * (texH * 0.6)
                                        let l = M * SIMD4(mid - cd.ts * (texW / 2), 1), r = M * SIMD4(mid + cd.ts * (texW / 2), 1)
                                        FileHandle.standardError.write(Data(String(format: "[trees] card key %016llX group %d foot %.2f,%.2f |ts| %.3f |tt| %.3f angle %.0f off %.1f halfWidth %.1f span %.2f..%.2f fit %.2f model %@ bottom %.2f %.2f %.2f top %.2f %.2f %.2f\n",
                                            f.textures[ti].key, group.count, p.x / p.w, p.y / p.w, simd_length(cd.ts), simd_length(cd.tt), ang,
                                            simd_length(SIMD2(d.x, d.z)), halfWidth, l.x / l.w, r.x / r.w,
                                            (2 * sil.maxRadius * simd_length(c.ts)) / max(1e-3, 2 * (m?.crownRadius ?? 1) * simd_length(c.tt) * sil.canopyTop),
                                            m?.id ?? "-", cd.bottom.x, cd.bottom.y, cd.bottom.z, cd.top.x, cd.top.y, cd.top.z).utf8))
                                    }
                                }
                                if let m = m {
                                    let height = simd_length(c.tt) * sil.canopyTop * rng.range(0.94, 1.06)
                                    let gameWidth = 2 * sil.maxRadius * simd_length(c.ts)
                                    // a leafy tree of crossed cards at its art's full width (a broad card can be twice its model's own
                                    // width); a lone card (the game shows it flat, often edge-on beside the view) no wider than a pine,
                                    // or its round crown reaches far into a view the card never entered
                                    let widest: Float = shape == .pine || group.count == 1 ? 1.35 : 2.3
                                    let width = min(widest, max(0.75, gameWidth / max(1e-3, 2 * m.crownRadius * height)))
                                    // upright in the world (the game's trees are; a card's t can lean with its texel map)
                                    let up = abs(c.tt.y) > 0.5 * simd_length(c.tt) ? SIMD3<Float>(0, c.tt.y < 0 ? -1 : 1, 0) : c.tt
                                    let verdict = addModel(m, RHLEForest.modelInstance(m, base: foot, up: up, height: height, width: width,
                                                                                       angle: rng.range(0, 2 * .pi), seed: rng.unit(), palette: pal,
                                                                                       bottom: c.bottom, top: c.top), height: height)
                                    // a model the camera passes through (dissolving, or gone) leaves the game's own cards: the view never
                                    // loses the tree the game shows
                                    if verdict == .drawn || verdict == .offScreen { continue }
                                }
                            }
                            var inst = RHLETreeInstance()
                            inst.base = SIMD4(c.base, rng.unit())
                            inst.axisX = SIMD4(across, 0)
                            // pines: the art along the view (axisY.w 1); leafy trees: the game's cards and more of them
                            inst.axisY = SIMD4(c.tt * hs, shape == .pine ? 1 : 0)
                            inst.axisZ = SIMD4(-across.z, 0, across.x, 0)
                            // the second card's trunk point in the tree's texel units (the axes are orthogonal, |x| = |z|)
                            let toSecond = second.base - c.base, unit = simd_length_squared(across)
                            inst.secondCard = SIMD4(simd_dot(toSecond, across) / unit, simd_dot(toSecond, SIMD3(inst.axisZ.x, inst.axisZ.y, inst.axisZ.z)) / unit, secondAngle, 0)
                            inst.colourBottom = c.bottom; inst.colourTop = c.top
                            inst.cornersA = packed(c); inst.cornersB = packed(second)
                            inst.canopy = sp.canopy
                            add(sp, seed: seed >> 8, instance: inst, height: simd_length(c.tt) * sil.canopyTop)
                        }
                        out.plans[i] = RHLEForestDrawPlan(uniforms: u, batches: [], wall: false, instances: 0)
                    case .wall:
                        let quads = wallQuadsOf[i] ?? []
                        let band = wallBand(f.textures[ti].key, frame: f, texture: ti)
                        let first = layerRecords.count / RHLEFrame.vertexStride
                        // a backdrop (every column end past backdropDistance from the track's paths) keeps the game's strip
                        let backdrop = !paths.isEmpty && !quads.contains { q in
                            [q.bottom[0].world, q.bottom[1].world].contains { paths.nearest(SIMD2($0.x, $0.z), reach: RHLEForest.backdropDistance) != nil }
                        }
                        if let lib = modelLibrary, !modelIds.isEmpty, !backdrop,
                           let pal = palette(f.textures[ti].key, frame: f, texture: ti, band: band) {
                            let tops = wallTops(f.textures[ti].key, frame: f, texture: ti)
                            var fullColumns: [WallQuad] = []
                            for q in RHLEForest.wallColumns(quads, among: wallColumns) {
                                if RHLEForest.debugModels {
                                    let pts = [q.bottom[0], q.bottom[1], q.top[0], q.top[1]].map { M * SIMD4($0.world, 1) }
                                    let path = [q.bottom[0].world, q.bottom[1].world].map { paths.nearest(SIMD2($0.x, $0.z), reach: 20000)?.distance ?? -1 }
                                    let mid = (q.bottom[0].world + q.bottom[1].world) / 2
                                    let faceDot = simd_dot(simd_normalize(q.face), simd_normalize(cam.eye - mid))
                                    FileHandle.standardError.write(Data(String(format: "[trees] wall key %016llX draw %d geom %08X mirrored %d face %.2f quads %d corners %@ t %.1f..%.1f / %.1f..%.1f band %.1f texH %d path %.0f %.0f\n",
                                        f.textures[ti].key, i, d.geomBits, f.mirrored ? 1 : 0, faceDot, quads.count, pts.map { String(format: "%.2f,%.2f", $0.x / $0.w, $0.y / $0.w) }.joined(separator: " "),
                                        q.tBottom[0], q.tTop[0], q.tBottom[1], q.tTop[1], band, f.textures[ti].h, path[0], path[1]).utf8))
                                }
                                var trees: [WallTree] = []
                                var kept = 0
                                let result = wallTrees(q, all: wallColumns, ids: modelIds, farIds: lib.wallsFar[f.textures[ti].key] ?? [], library: lib, palette: pal, inverse: inverse, entry: entry, eye: cam.eye, paths: paths,
                                          canopy: { RHLEForest.wallCanopy(q, tops: tops, texel: texel, u: $0, halfWidth: $1) }) { m, t, h, row in
                                    trees.append(WallTree(model: m, instance: t, height: h, finest: row >= 2 ? 1 : 0))
                                    let verdict = addModel(m, t, height: h, finest: row >= 2 ? 1 : 0, source: "wall\(row)", planted: true)
                                    if verdict == .drawn || verdict == .dissolving { kept += 1 }
                                }
                                // a column that lost most of its trees (to the road, in front of another strip, out of the view), got
                                // none, or is a piece of strip on its own (its rows taper away to a few trees) keeps the game's whole
                                // strip: never a bare understory where the game shows a forest
                                if kept == 0 || trees.count - kept + result.turnedAway > kept || result.isolated { fullColumns.append(q) }
                                if let here = here {
                                    wallTreeColumns[RHLEForest.wallColumnKey(q, texture: f.textures[ti].key, inverse: inverse, entry: entry)] = WallTreeColumn(trees: trees, inView: frameNumber,
                                        a: SIMD2(q.bottom[0].world.x, q.bottom[0].world.z), b: SIMD2(q.bottom[1].world.x, q.bottom[1].world.z), space: here)
                                }
                            }
                            var plan = RHLEForestDrawPlan(uniforms: u, batches: [], wall: true, instances: 0)
                            // the strip's dense body kept to the trunks under the front row's crowns (a third of its canopy band: a
                            // strip seen close is thousands of units tall, and more of it shows as the flat strip between the crowns),
                            // darker toward its ragged top; the model trees' crowns make the skyline above it
                            plan.uniforms.strip = SIMD4(band * 0.32, band * 0.08, 0.45, 0)
                            plan.understory = true
                            if !fullColumns.isEmpty {
                                let first = layerRecords.count / RHLEFrame.vertexStride
                                if let pb = prevBytes {
                                    pb.withUnsafeBytes { RHLEForest.stripTriangles(d, of: fullColumns, current: cur, previous: $0, into: &layerRecords, previous: &layerPrevious) }
                                } else {
                                    RHLEForest.stripTriangles(d, of: fullColumns, current: cur, previous: nil, into: &layerRecords, previous: &layerPrevious)
                                }
                                plan.layers = (first, layerRecords.count / RHLEFrame.vertexStride - first)
                            }
                            out.plans[i] = plan
                        } else {
                        for q in quads {
                            wallLayers(q, all: quads, clip: M, previousClip: P ?? M, shift: shift, textureWidth: texW, band: band, inverse: inverse,
                                       entry: entry, textureKey: f.textures[ti].key, eye: cam.eye, sun: sun, into: &layerRecords, previous: &layerPrevious)
                        }
                        var plan = RHLEForestDrawPlan(uniforms: u, batches: [], wall: true, instances: 0)
                        plan.layers = (first, layerRecords.count / RHLEFrame.vertexStride - first)
                        out.plans[i] = plan
                        }
                    }
                    // the cached wall trees whose strip is not drawn this frame: with the plan of each view's first planned draw, every
                    // tree tested against that view as any model tree is (moved by how far the eye has gone since they were planted:
                    // the frame's positions are the eye's); a column with a tree in a view stays kept
                    let view = f.viewEyes.count == 1 ? 0 : callViews[d.call]
                    if out.plans[i] != nil && !orphans.isEmpty && !orphanViews.contains(view), let here = here {
                        orphanViews.insert(view)
                        for (key, c) in orphans where !covered(c, in: here) {
                            var shown = false
                            for t in c.trees {
                                var moved = t.instance
                                let p = here.frame(c.space.game(SIMD3(moved.base.x, moved.base.y, moved.base.z)))
                                moved.base = SIMD4(p, moved.base.w)
                                let verdict = addModel(t.model, moved, height: t.height, finest: t.finest, source: "orphan", planted: true)
                                if verdict == .drawn || verdict == .dissolving { shown = true }
                            }
                            if shown { wallTreeColumns[key]?.inView = frameNumber }
                        }
                    }
                    // batches: by variant and level
                    list.sort { ($0.1, $0.2) < ($1.1, $1.2) }
                    var batches: [RHLEForestBatch] = []
                    for (sp, variant, level, inst) in list {
                        if let last = batches.last, last.variant == variant, last.level == level, last.species === sp {
                            batches[batches.count - 1].instanceCount += 1
                        } else {
                            batches.append(RHLEForestBatch(species: sp, variant: variant, level: level, firstInstance: instances.count, instanceCount: 1))
                        }
                        instances.append(inst)
                    }
                    out.plans[i]?.batches = batches
                    // by model and level, the shadow casters first in each batch (the shadow pass draws those only)
                    modelList.sort { ($0.0.id, $0.1, $0.3 ? 0 : 1) < ($1.0.id, $1.1, $1.3 ? 0 : 1) }
                    var modelBatches: [RHLETreeModelBatch] = []
                    for (m, level, inst, casts) in modelList {
                        if let last = modelBatches.last, last.model === m, last.level == level {
                            modelBatches[modelBatches.count - 1].instanceCount += 1
                        } else {
                            modelBatches.append(RHLETreeModelBatch(model: m, level: level, firstInstance: modelInstances.count, instanceCount: 1,
                                                                   shadowCount: 0))
                        }
                        if casts { modelBatches[modelBatches.count - 1].shadowCount += 1 }
                        modelInstances.append(inst)
                    }
                    out.plans[i]?.modelBatches = modelBatches
                    out.plans[i]?.instances = list.count + modelList.count
                }
            }
        }
        if overlay, let dir = RHLEForest.overlayDir {
            overlayLines.append("views \(f.mirrored ? 1 : 0) " + f.viewEyes.map { String(format: "%.2f %.2f %.2f", $0.x, $0.y, $0.z) }.joined(separator: " "))
            for (k, p) in trackPaths.debugPaths.enumerated() { overlayLines.append("path \(k) " + p.map { String(format: "%.1f %.1f", $0.x, $0.y) }.joined(separator: " ")) }
            // every triangle draw in order: its texture, render mode and clip-space box (which draw shows where, and its depth state)
            vertices.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
                let fl = raw.bindMemory(to: Float.self)
                for (k, d) in f.draws.enumerated() where d.kind == 0 && d.n >= 3 && d.first + d.n <= f.vertexCount {
                    var lo = SIMD3<Float>(repeating: .infinity), hi = SIMD3<Float>(repeating: -.infinity)
                    for v in d.first..<(d.first + d.n) {
                        let b = v * RHLEFrame.vertexStride / 4
                        let w = fl[b + 3]; guard w > 1e-3 else { continue }
                        let c = SIMD3(fl[b] / w, fl[b + 1] / w, w)
                        lo = simd_min(lo, c); hi = simd_max(hi, c)
                    }
                    let key = d.tex.first.flatMap { $0 >= 0 && $0 < f.textures.count ? f.textures[$0].key : nil } ?? 0
                    overlayLines.append(String(format: "alldraw %d key %016llX omL %08X geom %08X n %d x %.2f %.2f y %.2f %.2f w %.0f %.0f planned %d",
                                               k, key, d.omL, d.geomBits, d.n, lo.x, hi.x, lo.y, hi.y, lo.z, hi.z, out.plans[k] != nil ? 1 : 0))
                    let world = (d.first..<(d.first + d.n)).map { v -> String in
                        let b = v * RHLEFrame.vertexStride / 4
                        return String(format: "%.0f %.0f %.0f", fl[b + 6], fl[b + 7], fl[b + 8])
                    }
                    overlayLines.append("vtx \(k) " + world.joined(separator: " "))

                }
            }
            overlayPass = overlayFrame == frameNumber ? overlayPass + 1 : 0; overlayFrame = frameNumber
            if overlayLines.contains(where: { $0.hasPrefix("draw") }) {
                try? (overlayLines.joined(separator: "\n") + "\n").write(toFile: "\(dir)/overlay_\(frameNumber)_\(overlayPass).txt", atomically: false, encoding: .utf8)
            }
        }
        if RHLEForest.debugModels {
            let view0 = RHLETrackPathsInView(paths: trackPaths, space: RHLEFrameSpace(f, view: 0, eyes: shownEyes))
            let eyePath = view0.nearest(SIMD2(debugEye.x, debugEye.z), reach: 8000)?.distance ?? -1
            let drawnOnRoad = modelInstances.filter { view0.nearest(SIMD2($0.base.x, $0.base.z), reach: RHLEForest.roadClearance) != nil }.count
            FileHandle.standardError.write(Data(String(format: "[trees] frame %d candidates %d plans %d models offered %d off-screen %d at the eye %d on the road %d past the backdrop distance %d drawn %d (eye %.0f from the path) drawn on the road %d\n",
                frameNumber, candidates.count, out.plans.count, debugCounts.offered, debugCounts.offScreen, debugCounts.atEye, debugCounts.onRoad, debugCounts.backdrop,
                modelInstances.count, eyePath, drawnOnRoad).utf8))
            let eyes = (shownEyes ?? f.viewEyes).map { String(format: "%.1f,%.1f,%.1f", $0.x, $0.y, $0.z) }.joined(separator: " ")
            FileHandle.standardError.write(Data(String(format: "[trees] camera %.1f %.1f %.1f (frame units) views %@\n", debugEye.x, debugEye.y, debugEye.z, eyes).utf8))
            for (i, _) in candidates where out.plans[i] == nil {
                let d = f.draws[i]
                FileHandle.standardError.write(Data(String(format: "[trees] unplanned draw %d call %d key %016llX n %d (no projection fit)\n", i, d.call, f.textures[d.tex[0]].key, d.n).utf8))
            }
        }
        guard !out.plans.isEmpty else { return nil }
        if !instances.isEmpty {
            let n = instances.count * MemoryLayout<RHLETreeInstance>.stride
            if instanceRing.count < 8 { instanceRing.append(device.makeBuffer(length: max(n, 65536), options: .storageModeShared)!) }
            ringIndex = (ringIndex + 1) % instanceRing.count
            if instanceRing[ringIndex].length < n { instanceRing[ringIndex] = device.makeBuffer(length: n * 3 / 2, options: .storageModeShared)! }
            instances.withUnsafeBytes { instanceRing[ringIndex].contents().copyMemory(from: $0.baseAddress!, byteCount: n) }
            out.instanceBuffer = instanceRing[ringIndex]
        }
        if !layerRecords.isEmpty {
            out.layerBuffer = device.makeBuffer(bytes: [UInt8](layerRecords), length: layerRecords.count, options: .storageModeShared)
            out.layerPreviousBuffer = device.makeBuffer(bytes: [UInt8](layerPrevious), length: layerPrevious.count, options: .storageModeShared)
        }
        if !modelInstances.isEmpty {
            let n = modelInstances.count * MemoryLayout<RHLETreeModelInstance>.stride
            if modelRing.count < 8 { modelRing.append(device.makeBuffer(length: max(n, 65536), options: .storageModeShared)!) }
            modelRingIndex = (modelRingIndex + 1) % 8
            let r = modelRingIndex % modelRing.count
            if modelRing[r].length < n { modelRing[r] = device.makeBuffer(length: n * 3 / 2, options: .storageModeShared)! }
            modelInstances.withUnsafeBytes { modelRing[r].contents().copyMemory(from: $0.baseAddress!, byteCount: n) }
            out.modelInstanceBuffer = modelRing[r]
        }
        out.instanceCount = instances.count + modelInstances.count
        out.cpuMs = (CFAbsoluteTimeGetCurrent() - t0) * 1000
        lastCost = (out.cpuMs, out.instanceCount, out.plans.values.reduce(0) { total, plan in
            total + plan.batches.reduce(0) { $0 + $1.species.ranges[$1.variant][$1.level].count / 3 * $1.instanceCount } + plan.layers.count / 3
                + plan.modelBatches.reduce(0) { $0 + ($1.level >= 2 ? 2 : $1.model.triangles[$1.level]) * $1.instanceCount } })
        cache = (f, key, out)
        return out
    }

    // MARK: walls

    /// A wall quad: its two ends (bottom and top corners), texel t at each corner, the vertex colours.
    struct WallQuad {
        var bottom: [Vertex], top: [Vertex]      // [end A, end B]
        var tBottom: [Float], tTop: [Float]
        /// The face's normal by its first triangle's winding (the side the game draws it from when it culls back faces).
        var face = SIMD3<Float>()
    }

    /// The strip draw's quads: triangles paired by a shared edge (a lone triangle is completed as a parallelogram); each end is
    /// the pair of corners at one end of the texture's s.
    static func wallQuads(_ tris: [[Vertex]], texel: (SIMD2<Float>) -> SIMD2<Float>) -> [WallQuad] {
        var used = [Bool](repeating: false, count: tris.count)
        var quads: [WallQuad] = []
        func same(_ a: Vertex, _ b: Vertex) -> Bool { simd_distance(a.world, b.world) < 0.5 }
        for i in tris.indices where !used[i] {
            used[i] = true
            var corners = tris[i]
            if let j = tris.indices.first(where: { j in !used[j] && tris[j].filter { v in corners.contains { same($0, v) } }.count == 2 }) {
                used[j] = true
                if let extra = tris[j].first(where: { v in !corners.contains { same($0, v) } }) { corners.append(extra) }
            }
            if corners.count == 3 {   // the 4th corner: across the longest edge (the quad's diagonal)
                let e = [(0, 1, 2), (1, 2, 0), (0, 2, 1)].max { simd_distance(corners[$0.0].world, corners[$0.1].world) < simd_distance(corners[$1.0].world, corners[$1.1].world) }!
                let a = corners[e.0], c = corners[e.1], b = corners[e.2]
                corners.append(Vertex(world: a.world + c.world - b.world, gameWorld: a.gameWorld + c.gameWorld - b.gameWorld,
                                      st: a.st + c.st - b.st, rgba: (a.rgba + c.rgba) / 2))
            }
            guard corners.count == 4 else { continue }
            let bys = corners.sorted { texel($0.st).x < texel($1.st).x }
            let endA = [bys[0], bys[1]].sorted { texel($0.st).y < texel($1.st).y }
            let endB = [bys[2], bys[3]].sorted { texel($0.st).y < texel($1.st).y }
            guard simd_distance(endA[0].world, endB[0].world) > 1 else { continue }
            let w = tris[i]
            quads.append(WallQuad(bottom: [endA[0], endB[0]], top: [endA[1], endB[1]],
                                  tBottom: [texel(endA[0].st).y, texel(endB[0].st).y], tTop: [texel(endA[1].st).y, texel(endB[1].st).y],
                                  face: simd_cross(w[1].world - w[0].world, w[2].world - w[0].world)))
        }
        return quads
    }

    /// A wall's columns: each quad that stands on no other (its bottom edge is
    /// no other quad's top edge), reaching up through the quads stacked on it (a strip built in bands of t is one wall).
    static func wallColumns(_ quads: [WallQuad]) -> [WallQuad] {
        func meets(_ a: [Vertex], _ b: [Vertex]) -> Bool { simd_distance(a[0].world, b[0].world) < 2 && simd_distance(a[1].world, b[1].world) < 2 }
        var columns: [WallQuad] = []
        for q in quads where !quads.contains(where: { meets($0.top, q.bottom) }) {
            var column = q, steps = 0
            while steps < quads.count, let above = quads.first(where: { meets(column.top, $0.bottom) }) {
                column.top = above.top; column.tTop = above.tTop; steps += 1
            }
            columns.append(column)
        }
        return columns
    }
    /// The columns of `all` that stand on one of `quads` (a draw's own columns, the bands of other draws included).
    static func wallColumns(_ quads: [WallQuad], among all: [WallQuad]) -> [WallQuad] {
        all.filter { c in quads.contains { simd_distance($0.bottom[0].world, c.bottom[0].world) < 0.01 && simd_distance($0.bottom[1].world, c.bottom[1].world) < 0.01 } }
    }

    /// A wall's depth: 3 layers of its own strip close behind it, each a little further back and darker, its texture shifted along
    /// (the repeats do not line up; one shift per wall and layer, so joined quads stay continuous) and its canopy band raised a
    /// little, by an amount that wanders along the wall. A layer is the strip in two parts: its opaque body (t below `band`, the
    /// texture's lowest row with sky in it), stretched to meet the raised band and hidden behind the strip in front, and the band
    /// itself at its own size with its own alpha cut-out, so the sky shows between the treetops of every layer. An open end steps
    /// in from layer to layer (a taper, no slab). The strip's one canopy line becomes several ragged lines at different depths.
    func wallLayers(_ q: WallQuad, all: [WallQuad], clip M: simd_float4x4, previousClip P: simd_float4x4, shift: SIMD2<Float>,
                    textureWidth: Float, band: Float, inverse: simd_float4x4, entry: Int64, textureKey: UInt64, eye: SIMD3<Float>,
                    sun: SIMD3<Float>, into records: inout Data, previous: inout Data) {
        let a = q.bottom[0].world, b = q.bottom[1].world
        let along = b - a
        let length = simd_length(SIMD2(along.x, along.z))
        // the wall's height at each end: its whole column (a wall can be quads stacked in bands of t), so stacked quads' layers
        // move back and rise together
        func columnHeight(_ e: Int) -> Float {
            let p = q.bottom[e].world
            var low = min(p.y, q.top[e].world.y), high = max(p.y, q.top[e].world.y)
            for o in all {
                for oe in 0..<2 where simd_distance(SIMD2(o.bottom[oe].world.x, o.bottom[oe].world.z), SIMD2(p.x, p.z)) < 2 {
                    low = min(low, o.bottom[oe].world.y, o.top[oe].world.y); high = max(high, o.bottom[oe].world.y, o.top[oe].world.y)
                }
            }
            return high - low
        }
        let height = (columnHeight(0) + columnHeight(1)) / 2
        guard length > 1, height > 1 else { return }
        var behind = simd_normalize(SIMD3(-along.z, 0, along.x))
        if simd_dot(behind, (a + b) / 2 - eye) < 0 { behind = -behind }
        let modelA = RHLEForest.modelKey(q.bottom[0].gameWorld, inverse: inverse), modelB = RHLEForest.modelKey(q.bottom[1].gameWorld, inverse: inverse)
        func joined(_ e: Int, _ m: SIMD3<Int32>) -> Bool {
            let key = SIMD4(m, Int32(truncatingIfNeeded: entry))
            if joinedEnds.contains(key) { return true }
            let p = q.bottom[e].world
            let hit = all.contains { o in
                (o.bottom[0].world != q.bottom[0].world || o.bottom[1].world != q.bottom[1].world) &&
                (simd_distance(o.bottom[0].world, p) < 2 || simd_distance(o.bottom[1].world, p) < 2)
            }
            if hit { joinedEnds.insert(key) }
            return hit
        }
        let openA = !joined(0, modelA), openB = !joined(1, modelB)
        // the gentle sun on the wall's face (toward the road)
        let lit = 1 + 0.2 * (simd_dot(-behind, sun) - 0.2)
        // a slow wave along the wall in model space (the same at a shared end: continuous across quads)
        func wave(_ m: SIMD3<Int32>, _ k: Int) -> Float {
            let x = Float(m.x) * 0.5, z = Float(m.z) * 0.5, phase = Float(k) * 2.1
            return 0.5 + 0.5 * (0.6 * sin(x * 0.0013 + z * 0.0009 + 1.7 + phase) + 0.4 * sin(x * 0.0031 - z * 0.0027 + 0.3 + phase))
        }
        for k in 1...3 {
            let layer = Float(k)
            let depth = height * [0, 0.25, 0.5, 0.8][k]
            var rng = RHLEForestRandom(RHLEForestRandom.hash([entry, Int64(bitPattern: textureKey), Int64(k)]))
            let sShift = rng.range(0.2, 0.8) * textureWidth / max(shift.x, 1e-6)
            let shade = powf(0.84, layer) * lit
            let inset = min(0.45, height * 0.15 * layer / length)
            let u0: Float = openA ? inset : 0, u1: Float = openB ? 1 - inset : 1
            let raise = [wave(modelA, k), wave(modelB, k)].map { height * (0.025 * layer - 0.05 + 0.12 * $0) }
            // a point of the layer at end `end` (0 / 1, before the inset), texel row t: its world position, st and colour
            func point(_ end: Int, _ t: Float, raised: Bool) -> (SIMD3<Float>, SIMD2<Float>, SIMD4<Float>) {
                let span = q.tTop[end] - q.tBottom[end]
                let f = span > 1e-3 ? min(1, max(0, (t - q.tBottom[end]) / span)) : 1
                let bottom = q.bottom[end], top = q.top[end]
                let up = top.world - bottom.world
                let w = bottom.world + up * f + simd_normalize(up) * (raised ? raise[end] : 0) + behind * depth
                let rgba = bottom.rgba + (top.rgba - bottom.rgba) * f
                return (w, bottom.st + (top.st - bottom.st) * f + SIMD2(sShift, 0), SIMD4(rgba.x * shade, rgba.y * shade, rgba.z * shade, rgba.w))
            }
            func lerp(_ p: (SIMD3<Float>, SIMD2<Float>, SIMD4<Float>), _ r: (SIMD3<Float>, SIMD2<Float>, SIMD4<Float>), _ u: Float) -> (SIMD3<Float>, SIMD2<Float>, SIMD4<Float>) {
                (p.0 + (r.0 - p.0) * u, p.1 + (r.1 - p.1) * u, p.2 + (r.2 - p.2) * u)
            }
            // rows: the ground, the band's foot (raised), the top (raised)
            let rows: [(t: (Int) -> Float, raised: Bool)] = [({ q.tBottom[$0] }, false), ({ min(band, q.tTop[$0]) }, true), ({ q.tTop[$0] }, true)]
            for r in 0..<2 {
                let lowA = point(0, rows[r].t(0), raised: rows[r].raised), lowB = point(1, rows[r].t(1), raised: rows[r].raised)
                let highA = point(0, rows[r + 1].t(0), raised: rows[r + 1].raised), highB = point(1, rows[r + 1].t(1), raised: rows[r + 1].raised)
                let ab = lerp(lowA, lowB, u0), bb = lerp(lowA, lowB, u1), bt = lerp(highA, highB, u1), at = lerp(highA, highB, u0)
                if simd_distance(at.0, ab.0) < 1e-3 && simd_distance(bt.0, bb.0) < 1e-3 { continue }
                for c in [ab, bb, bt, ab, bt, at] {
                    func record(_ m: simd_float4x4) -> Data {
                        let p = m * SIMD4(c.0, 1)
                        var floats: [Float] = [p.x, p.y, p.z, p.w, c.1.x, c.1.y, c.0.x, c.0.y, c.0.z]
                        var d = Data(bytes: &floats, count: 36)
                        var rgba = [UInt8](arrayLiteral: UInt8(min(255, max(0, c.2.x * 255))), UInt8(min(255, max(0, c.2.y * 255))),
                                           UInt8(min(255, max(0, c.2.z * 255))), UInt8(min(255, max(0, c.2.w * 255))))
                        d.append(&rgba, count: 4)
                        return d
                    }
                    records.append(record(M)); previous.append(record(P))
                }
            }
        }
    }

    /// What became of a model tree offered for a frame.
    enum ModelVerdict { case drawn, dissolving, offScreen, atEye, offTrack }

    /// The draw's own triangles (its vertex records as the game gave them) that stand on one of `columns` (their middle within a
    /// column's length and a few units of its line): the game's whole strip there.
    static func stripTriangles(_ d: RHLEDraw, of columns: [WallQuad], current cur: UnsafeRawBufferPointer, previous prev: UnsafeRawBufferPointer?,
                               into records: inout Data, previous: inout Data) {
        let stride = RHLEFrame.vertexStride
        for v in Swift.stride(from: d.first, to: d.first + d.n - 2, by: 3) {
            var mid = SIMD2<Float>()
            for k in 0..<3 {
                let p = cur.baseAddress!.advanced(by: (v + k) * stride).assumingMemoryBound(to: Float.self)
                mid += SIMD2(p[6], p[8]) / 3
            }
            let on = columns.contains { q in
                let a = SIMD2(q.bottom[0].world.x, q.bottom[0].world.z), b = SIMD2(q.bottom[1].world.x, q.bottom[1].world.z)
                let along = b - a, length = simd_length(along)
                guard length > 1 else { return false }
                let u = simd_dot(mid - a, along) / (length * length)
                // (a strip can lean: its middle stands off its foot's line by up to half its lean)
                let lean = max(simd_distance(SIMD2(q.top[0].world.x, q.top[0].world.z), a), simd_distance(SIMD2(q.top[1].world.x, q.top[1].world.z), b))
                return u > -0.01 && u < 1.01 && abs(simd_dot(mid - a, SIMD2(-along.y, along.x)) / length) < 8 + lean
            }
            guard on else { continue }
            records.append(Data(bytes: cur.baseAddress!.advanced(by: v * stride), count: 3 * stride))
            previous.append(Data(bytes: (prev ?? cur).baseAddress!.advanced(by: v * stride), count: 3 * stride))
        }
    }

    /// A forest strip texture's canopy band: the lowest texel row with sky in it (rows below are the opaque body), cached by key.
    func wallBand(_ key: UInt64, frame f: RHLEFrame, texture i: Int) -> Float {
        if let b = wallBands[key] { return b }
        let info = f.textures[i]
        var band = Float(info.h)
        if let px = f.decodedPixels(i), px.count >= info.w * info.h * 4 {
            px.withUnsafeBytes { (p: UnsafeRawBufferPointer) in
                for y in 0..<info.h {
                    var clear = 0
                    for x in 0..<info.w where p[(y * info.w + x) * 4 + 3] <= 127 { clear += 1 }
                    if clear * 50 > info.w { band = Float(y); return }   // more than 2% of the row is sky
                }
            }
        }
        wallBands[key] = band
        return band
    }

    /// A strip texture's opaque top per texel column (s): one past its highest opaque row (row 0 at the ground), 0 where the column
    /// is clear; empty when the texels are not known.
    func wallTops(_ key: UInt64, frame f: RHLEFrame, texture i: Int) -> [Float] {
        if let t = wallTopsByKey[key] { return t }
        let info = f.textures[i]
        var tops: [Float] = []
        if let px = f.decodedPixels(i), px.count >= info.w * info.h * 4 {
            tops = [Float](repeating: 0, count: info.w)
            px.withUnsafeBytes { (p: UnsafeRawBufferPointer) in
                for x in 0..<info.w {
                    for y in stride(from: info.h - 1, through: 0, by: -1) where p[(y * info.w + x) * 4 + 3] > 127 { tops[x] = Float(y + 1); break }
                }
            }
        }
        wallTopsByKey[key] = tops
        return tops
    }

    /// The strip art's opaque top over u ± halfWidth along column `q` (texel map `texel`), as a share of the column's height: the
    /// highest of the columns' tops (texel s wraps: the strip repeats along the wall), 1 when the texels are not known.
    static func wallCanopy(_ q: WallQuad, tops: [Float], texel: (SIMD2<Float>) -> SIMD2<Float>, u: Float, halfWidth: Float) -> Float {
        guard !tops.isEmpty else { return 1 }
        let tb = q.tBottom[0] + (q.tBottom[1] - q.tBottom[0]) * u, tt = q.tTop[0] + (q.tTop[1] - q.tTop[0]) * u
        guard tt - tb > 1e-3 else { return 1 }
        let sA = texel(q.bottom[0].st).x, sB = texel(q.bottom[1].st).x
        let s0 = sA + (sB - sA) * max(0, u - halfWidth), s1 = sA + (sB - sA) * min(1, u + halfWidth)
        let lo = Int(floor(min(s0, s1))), hi = Int(floor(max(s0, s1)))
        let n = tops.count
        var top: Float = 0
        for s in stride(from: lo, through: hi, by: max(1, (hi - lo) / 64)) { top = max(top, tops[((s % n) + n) % n]) }
        return min(1, max(0, (top - tb) / (tt - tb)))
    }
}

extension RHLEForest {
    /// The forest's pipelines (fragment, vertex function): trees, and a wall's understory strip.
    static let pipelineFunctions = [("rhle_fs_tree", "rhle_vs_tree"), ("rhle_fs_wall_understory", "rhle_vs"),
                                    ("rhle_fs_tree_model", "rhle_vs_tree_model"), ("rhle_fs_tree_impostor", "rhle_vs_tree_impostor")]
}

extension RHLERenderer {
    /// The look's shadow pass: the trees from the sun, alpha-tested (texels and card masks).
    func forestShadowPipeline() -> MTLRenderPipelineState? {
        let key = "shadow|forest"
        if let p = pipelines[key] { return p }
        let d = MTLRenderPipelineDescriptor()
        d.vertexFunction = library.makeFunction(name: "rhle_vs_tree_shadow")
        d.fragmentFunction = library.makeFunction(name: "rhle_fs_tree_shadow")
        d.depthAttachmentPixelFormat = RHLELook.shadowFormat
        let p = try? device.makeRenderPipelineState(descriptor: d)
        pipelines[key] = p
        return p
    }

    /// Draw a tree or wall draw as the forest: the trees in instanced batches with the draw's state (combiner, fog, depth, its
    /// texture), and a wall's strip as the understory. In the look's shadow pass only the trees, into the shadow map.
    func drawForest(_ plan: RHLEForestDrawPlan, forest ff: RHLEForestFrame, d: RHLEDraw, frame: RHLEFrame, enc: MTLRenderCommandEncoder,
                    width: Int, height: Int, sx: Float, sy: Float, squeeze: Float, scissorX: (Float, Float)?, fog: SIMD2<Float>?) {
        var s = drawState(d, sx: sx)
        if pass == .lookScene { setLookTargets(&s, d: d, car: false) }
        if let fog = fog { s.u.fogp = SIMD4(1, fog.x, fog.y, 0) }
        bindTiles(d, state: &s, frame: frame, enc: enc)
        var u = plan.uniforms
        func drawTrees() {
            guard let ib = ff.instanceBuffer else { return }
            enc.setVertexBytes(&u, length: MemoryLayout<RHLEForestU>.stride, index: 1)
            enc.setVertexBuffer(ib, offset: 0, index: 4)
            for b in plan.batches {
                let r = b.species.ranges[b.variant][b.level]
                enc.setVertexBuffer(b.species.buffer, offset: 0, index: 0)
                enc.drawPrimitives(type: .triangle, vertexStart: r.first, vertexCount: r.count, instanceCount: b.instanceCount, baseInstance: b.firstInstance)
                stats.triangles += r.count / 3 * b.instanceCount
            }
            enc.setVertexBuffer(ring[ringIndex], offset: 0, index: 0)   // the draw-list vertices again
        }
        if pass == .lookShadow {
            enc.setDepthStencilState(depthState(compare: true, update: true))
            enc.setDepthBias(1, slopeScale: 1.5, clamp: 0)
            enc.setScissorRect(MTLScissorRect(x: 0, y: 0, width: width, height: height))
            defer { drawTreeModels(plan, forest: ff, state: s, enc: enc) }
            guard !plan.batches.isEmpty, let ps = forestShadowPipeline() else { return }
            enc.setRenderPipelineState(ps)
            enc.setFragmentBytes(&s.u, length: MemoryLayout<RHLEDrawU>.stride, index: 0)
            drawTrees()
            return
        }
        guard setState(s, d: d, enc: enc, width: width, height: height, sx: sx, sy: sy, squeeze: squeeze, glb: false, scissorX: scissorX) else { return }
        enc.setFragmentBytes(&s.u, length: MemoryLayout<RHLEDrawU>.stride, index: 0)
        enc.setFragmentBytes(&u, length: MemoryLayout<RHLEForestU>.stride, index: 1)
        // the model trees last: they bind their own textures over the draw's tiles
        defer { drawTreeModels(plan, forest: ff, state: s, enc: enc) }
        if plan.understory {
            // the strip cut down to the dark understory at the model trees' feet
            guard let ps = pipeline(fragment: "rhle_fs_wall_understory", blend: .opaque, glb: false, alphaToCoverage: s.alphaToCoverage,
                                    writesDepth: s.writesDepth, lookTargets: s.lookTargets, vertex: "rhle_vs") else { return }
            enc.setRenderPipelineState(ps)
            enc.setFragmentBytes(&s.u, length: MemoryLayout<RHLEDrawU>.stride, index: 0)
            enc.setFragmentBytes(&u, length: MemoryLayout<RHLEForestU>.stride, index: 1)
            var xform = SIMD4<Float>(u.xform.x, u.xform.y, 0, 0)
            enc.setVertexBytes(&xform, length: MemoryLayout<SIMD4<Float>>.stride, index: 1)
            enc.drawPrimitives(type: .triangle, vertexStart: d.first, vertexCount: d.n)
            stats.triangles += d.n / 3
            // the columns that keep the game's whole strip (their trees turned away): its own triangles again, as the game draws them
            if plan.layers.count > 0, let lb = ff.layerBuffer,
               setState(s, d: d, enc: enc, width: width, height: height, sx: sx, sy: sy, squeeze: squeeze, glb: false, scissorX: scissorX) {
                enc.setFragmentBytes(&s.u, length: MemoryLayout<RHLEDrawU>.stride, index: 0)
                enc.setVertexBytes(&xform, length: MemoryLayout<SIMD4<Float>>.stride, index: 1)
                enc.setVertexBuffer(lb, offset: 0, index: 0)
                enc.setVertexBuffer(previousPositions != nil ? ff.layerPreviousBuffer : lb, offset: 0, index: 3)
                enc.drawPrimitives(type: .triangle, vertexStart: plan.layers.first, vertexCount: plan.layers.count)
                stats.triangles += plan.layers.count / 3
                enc.setVertexBuffer(ring[ringIndex], offset: 0, index: 0)
                enc.setVertexBuffer(previousPositions ?? ring[ringIndex], offset: 0, index: 3)
            }
            return
        }
        if plan.wall {
            // the strip as the game draws it, then its layers behind it with the same state
            var xform = SIMD4<Float>(u.xform.x, u.xform.y, 0, 0)
            enc.setVertexBytes(&xform, length: MemoryLayout<SIMD4<Float>>.stride, index: 1)
            enc.drawPrimitives(type: .triangle, vertexStart: d.first, vertexCount: d.n)
            stats.triangles += d.n / 3
            if plan.layers.count > 0, let lb = ff.layerBuffer {
                enc.setVertexBuffer(lb, offset: 0, index: 0)
                enc.setVertexBuffer(previousPositions != nil ? ff.layerPreviousBuffer : lb, offset: 0, index: 3)
                enc.drawPrimitives(type: .triangle, vertexStart: plan.layers.first, vertexCount: plan.layers.count)
                stats.triangles += plan.layers.count / 3
                enc.setVertexBuffer(ring[ringIndex], offset: 0, index: 0)
                enc.setVertexBuffer(previousPositions ?? ring[ringIndex], offset: 0, index: 3)
            }
            return
        }
        guard !plan.batches.isEmpty, let ps = pipeline(fragment: "rhle_fs_tree", blend: .opaque, glb: false, alphaToCoverage: s.alphaToCoverage,
                                                      writesDepth: s.writesDepth, lookTargets: s.lookTargets, vertex: "rhle_vs_tree") else { return }
        enc.setRenderPipelineState(ps)
        drawTrees()
    }
}
