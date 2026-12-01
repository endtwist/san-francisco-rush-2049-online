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
// With high quality (RHLEConfig.trees3D) each recognised tree is drawn as a volumetric tree at the same place, height and width,
// and each wall as 4 staggered rows of such trees along and behind the strip, the strip itself cut down to a dark understory:
//  - pines: a trunk and stacked, irregular cone tiers, each a cone shell with a ragged alpha-cut bottom edge plus a ring of
//    drooping branch cards;
//  - leafy trees: a trunk and a lumpy core shell fitted to the texture's silhouette, covered in leaf-cluster cards facing out of
//    the canopy volume;
//  every part textured with the species' own texels (a card samples the texels where it would sit on the game's card), lit by
//  the look's sun with the volume's normal (a soft wrap, sky / ground ambient, self-shadow through the canopy ellipsoid, a little
//  back-light at thin edges). Variation per instance comes from its model-space position (stable frame to frame, the same on
//  every machine). Three levels of detail by screen size, cross-faded by a dither. The meshes are built once per species
//  (RHLETreeMeshBuilder); a frame only fills an instance buffer. The GL / WebGL 2 port is Rush2049-Win/src/hle_forest.c.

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
        0xAA30779771C63B24: .leafy,   // track 3's orange autumn tree (N64 art only)
    ]
    /// Forest-wall strip textures and the shape of the trees grown along them.
    static let walls: [UInt64: Shape] = [
        0x18BA175BA2D14107: .pine,    // tracks 1, 2, 4, 6
        0x4264D711BA707EF1: .pine,    // track 2
        0xA5E1CFEBE70D763D: .pine,    // track 3 (a wall's end piece)
        0x958D91694FFC4166: .pine,    // track 3
        0x38F27B8E8A824DEA: .leafy,   // track 2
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

    /// A synthetic silhouette for the trees of a forest wall: `height` texels tall (the strip's canopy line).
    init(wallTreeOf shape: RHLEForestCatalog.Shape, width w: Int, height: Float) {
        width = w
        self.height = Int(height.rounded(.up))
        trunkS = 0
        trunkRadius = max(0.8, height * 0.018)
        canopyLine = height
        let h = self.height
        switch shape {
        case .pine:
            canopyBottom = height * 0.10; canopyTop = height
            radius = (0..<h).map { y in
                let f = (Float(y) + 0.5 - height * 0.10) / (height * 0.90)
                return f < 0 || f > 1 ? 0 : height * 0.26 * powf(1 - f, 0.92) + height * 0.012
            }
        case .leafy:
            canopyBottom = height * 0.22; canopyTop = height
            radius = (0..<h).map { y in
                let f = (Float(y) + 0.5 - height * 0.22) / (height * 0.78) * 2 - 1
                return abs(f) > 1 ? 0 : height * 0.30 * powf(1 - f * f, 0.45)
            }
        }
        offset = [Float](repeating: 0, count: h)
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
/// (ambient occlusion, kind, card seed, -). Kinds: 0 trunk, 1 card, 2 cone shell (ragged lower edge), 3 core shell.
struct RHLETreeMeshVertex {
    var pos: SIMD3<Float>, normal: SIMD3<Float>, texel: SIMD2<Float>, card: SIMD2<Float>
    var ao: Float, kind: Float, seed: Float, size: Float = 0
    func append(to out: inout [Float]) {
        out += [pos.x, pos.y, pos.z, normal.x, normal.y, normal.z, texel.x, texel.y, card.x, card.y, ao, kind, seed, size]
    }
    static let floats = 14
    /// Kinds (RHLEForestShaders): trunk / branch, leaf cluster, cone tier shell, core shell, needle spray, a pine's leader (tip),
    /// a revolved shell of a game tree's texture, its opaque core.
    static let trunk: Float = 0, leafCluster: Float = 1, tierShell: Float = 2, coreShell: Float = 3, needleSpray: Float = 4, leader: Float = 5,
                      revolvedShell: Float = 6, revolvedCore: Float = 7, artCard: Float = 8
}

/// Builds a species' meshes: `RHLETreeMeshBuilder.levels` levels of detail of one variant.
/// The foliage is clusters: small cards that face the eye from their place in the canopy (the vertex shader turns them; `pos` is
/// the cluster's centre, `size` its half width), masked into a leaf cluster or a needle spray and lit with the canopy volume's
/// normal, so a tree has depth and no flat face from any side. Under them, a shell (cone tiers for a pine, a lumpy core for a
/// leafy tree) in the canopy's darker interior colours fills the gaps.
struct RHLETreeMeshBuilder {
    static let levels = 3
    static let variants = 4
    let shape: RHLEForestCatalog.Shape
    let silhouette: RHLETreeSilhouette
    /// The texel a point of the tree samples (front projection for a tree; the wall texture's foliage / trunk bands for a wall).
    let texel: (SIMD3<Float>, _ trunk: Bool) -> SIMD2<Float>
    var vertices: [RHLETreeMeshVertex] = []
    /// A game tree: the texture itself wrapped round the trunk (buildRevolved), not foliage clusters (a wall's trees).
    var revolved = false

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
            // a leafy tree keeps its texture's holes: no opaque core (the background shows through its gaps)
            if shape == .leafy && shell.kind == RHLETreeMeshVertex.revolvedCore { continue }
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
    /// How deep p is in the canopy ellipsoid: 0 at its surface or outside, 1 at its centre.
    func depth(_ p: SIMD3<Float>) -> Float {
        let r = canopyRadii
        let q = SIMD3(p.x / r.x, (p.y - canopyCentre) / r.y, p.z / r.x)
        return max(0, 1 - simd_length(q))
    }

    mutating func quad(_ a: RHLETreeMeshVertex, _ b: RHLETreeMeshVertex, _ c: RHLETreeMeshVertex, _ d: RHLETreeMeshVertex) {
        vertices += [a, b, c, a, c, d]
    }

    /// A tapered n-sided cylinder (trunk, branch) from p0 to p1.
    mutating func limb(from p0: SIMD3<Float>, to p1: SIMD3<Float>, radius r0: Float, _ r1: Float, sides: Int) {
        let axis = simd_normalize(p1 - p0)
        var side = simd_cross(axis, SIMD3(0, 0, 1))
        if simd_length(side) < 1e-3 { side = simd_cross(axis, SIMD3(1, 0, 0)) }
        side = simd_normalize(side)
        let other = simd_cross(axis, side)
        for k in 0..<sides {
            let a0 = Float(k) / Float(sides) * 2 * .pi, a1 = Float(k + 1) / Float(sides) * 2 * .pi
            let n0 = side * cos(a0) + other * sin(a0), n1 = side * cos(a1) + other * sin(a1)
            func v(_ p: SIMD3<Float>, _ n: SIMD3<Float>, _ u: Float) -> RHLETreeMeshVertex {
                RHLETreeMeshVertex(pos: p, normal: n, texel: texel(p, true), card: SIMD2(u, 0), ao: 0.35, kind: RHLETreeMeshVertex.trunk, seed: 0)
            }
            quad(v(p0 + n0 * r0, n0, 0), v(p0 + n1 * r0, n1, 1), v(p1 + n1 * r1, n1, 1), v(p1 + n0 * r1, n0, 0))
        }
    }

    /// A foliage cluster at c, `half` wide either side: four corners at its centre (the vertex shader spreads them toward the eye),
    /// its texels an upright crop of the texture where the cluster sits.
    mutating func cluster(at c: SIMD3<Float>, half: Float, ao: Float, seed: Float, kind: Float, texelScale: Float = 1) {
        let centreTexel = texel(c, false)
        let n = volumeNormal(c)
        func v(_ x: Float, _ y: Float) -> RHLETreeMeshVertex {
            RHLETreeMeshVertex(pos: c, normal: n, texel: centreTexel + SIMD2(x, -y) * half * texelScale, card: SIMD2(x, y),
                               ao: ao, kind: kind, seed: seed, size: half)
        }
        quad(v(-1, -1), v(1, -1), v(1, 1), v(-1, 1))
    }

    /// A shell vertex: the interior's colours (the texture under it, magnified: no stroke detail to streak), darker inside.
    func shellVertex(_ p: SIMD3<Float>, normal: SIMD3<Float>, card: SIMD2<Float>, ao: Float, kind: Float, seed: Float) -> RHLETreeMeshVertex {
        let q = SIMD3(p.x * 0.35, canopyCentre + (p.y - canopyCentre) * 0.6, p.z * 0.35)
        return RHLETreeMeshVertex(pos: p, normal: normal, texel: texel(q, false), card: card, ao: ao, kind: kind, seed: seed)
    }

    /// One variant's mesh at one level of detail.
    mutating func build(variant: Int, level: Int, seed: UInt64) {
        var rng = RHLEForestRandom(seed &+ UInt64(variant) &* 0x51ED2701)
        if revolved { buildRevolved(level: level, rng: &rng); return }
        switch shape {
        case .pine: buildPine(level: level, rng: &rng)
        case .leafy: buildLeafy(level: level, rng: &rng)
        }
    }

    mutating func buildPine(level: Int, rng: inout RHLEForestRandom) {
        let s = silhouette
        let yb = s.canopyBottom, yt = s.canopyTop, h = max(1, yt - yb)
        let tiers = [7, 5, 4][level], clustersPerTier = [16, 13, 10][level], segments = [12, 9, 6][level]
        let grow: Float = [1, 1.2, 1.45][level]
        limb(from: SIMD3(0, 0, 0), to: SIMD3(0, yb + h * 0.55, 0), radius: s.trunkRadius, s.trunkRadius * 0.45, sides: [6, 4, 3][level])
        let phase = rng.range(0, 2 * .pi)
        for k in 0..<tiers {
            // tiers from the bottom up, a little closer near the top; each reaches well into the one above
            let f0 = Float(k) / Float(tiers), f1 = Float(k + 1) / Float(tiers)
            let bottomY = yb + h * powf(f0, 1.1) * 0.95 + (k == 0 ? 0 : rng.range(-0.025, 0.025) * h)
            let topY = k == tiers - 1 ? yt : min(yt, yb + h * powf(f1, 1.1) * 0.95 + h * 0.75 / Float(tiers))
            let sampleY = min(yt - 1, bottomY + (topY - bottomY) * 0.12)
            let R = max(s.trunkRadius * 2, s.radius(at: sampleY) * rng.range(0.92, 1.06))
            let offX = s.offset(at: sampleY) * 0.5
            let tierH = topY - bottomY
            let droop = tierH * rng.range(0.10, 0.22)
            // the cone shell, inside the clusters: apex ring to the bottom ring, its lower edge ragged (the mask)
            var ring: [(top: SIMD3<Float>, bottom: SIMD3<Float>, n: SIMD3<Float>, u: Float)] = []
            let twist = rng.range(0, 2 * .pi)
            for j in 0...segments {
                let jj = j % segments
                var local = RHLEForestRandom(UInt64(k * 131 + jj) &+ rng.state)
                let a = Float(jj) / Float(segments) * 2 * .pi + twist + (jj == 0 ? 0 : local.range(-0.12, 0.12))
                let dir = SIMD3(cos(a), 0, sin(a))
                let bottom = SIMD3(offX, bottomY - droop * local.range(0.6, 1.3), 0) + dir * R * local.range(0.52, 0.68)
                let top = SIMD3(offX * 0.3, topY - tierH * 0.18, 0) + dir * R * 0.06   // under the sprays: no clean cone point
                let slope = simd_normalize(bottom - top)
                let n = simd_normalize(simd_cross(simd_cross(slope, SIMD3(0, 1, 0)), slope)) * -1
                ring.append((top, bottom, simd_dot(n, dir) < 0 ? -n : n, Float(j) / Float(segments)))
            }
            for j in 0..<segments {
                let a = ring[j], b = ring[j + 1]
                func v(_ p: SIMD3<Float>, _ n: SIMD3<Float>, _ u: Float, _ vv: Float) -> RHLETreeMeshVertex {
                    // the texture's own detail, running up the cone's slope (its height would stretch it into streaks)
                    let slant = simd_distance(a.top, a.bottom)
                    let q = SIMD3(p.x, bottomY + (1 - vv) * slant * 0.6, p.z)
                    return RHLETreeMeshVertex(pos: p, normal: simd_normalize(simd_normalize(n) * 0.6 + volumeNormal(p) * 0.4),
                                              texel: texel(q, false), card: SIMD2(u, vv), ao: 0.35 + 0.4 * (1 - vv),
                                              kind: RHLETreeMeshVertex.tierShell, seed: Float(k) * 0.137 + phase)
                }
                quad(v(a.top, a.n, a.u, 0), v(b.top, b.n, b.u, 0), v(b.bottom, b.n, b.u, 1), v(a.bottom, a.n, a.u, 1))
            }
            // needle sprays over the tier's cone, most toward its drooping rim
            for _ in 0..<clustersPerTier {
                let a = rng.range(0, 2 * .pi)
                let dir = SIMD3(cos(a), 0, sin(a))
                // most along the rim (the tier's drooping edge: a shelf, with the shade under it), the rest filling the cone
                let rim = rng.unit() < 0.7
                let rho = R * (rim ? rng.range(0.5, 0.8) : rng.range(0.25, 0.5))   // on the shell's surface; a spray reaches about R
                let surfaceY = bottomY + (1 - rho / R) * tierH * 0.8 - droop * rho / R
                let centre = SIMD3(offX, surfaceY + tierH * rng.range(-0.02, rim ? 0.05 : 0.1), 0) + dir * rho
                // the spray stays on its tier: it reaches no further than the tier's radius
                let half = min(R * rng.range(0.17, 0.24) * grow, max(R * 0.12, R * 1.02 - rho))
                cluster(at: centre, half: half, ao: 0.04 + 0.3 * (1 - rho / R), seed: rng.unit(), kind: RHLETreeMeshVertex.needleSpray)
            }
            // the leader: narrowing sprays up the top tier to the tree's tip, so the crown is a spire and no clean cone point
            if k == tiers - 1 {
                let n = [4, 3, 2][level]
                for j in 0..<n {
                    let f = (Float(j) + 0.5) / Float(n)
                    let y = topY - tierH * (1 - f) * 0.85 - tierH * 0.06
                    let centre = SIMD3(offX * 0.3 + rng.range(-0.05, 0.05) * R, y, rng.range(-0.05, 0.05) * R)
                    cluster(at: centre, half: max(1, R * (0.32 - 0.22 * f) * min(grow, 1.3)), ao: 0.03, seed: rng.unit(),
                            kind: RHLETreeMeshVertex.leader)
                }
            }
        }
    }

    mutating func buildLeafy(level: Int, rng: inout RHLEForestRandom) {
        let s = silhouette
        let yb = s.canopyBottom, yt = s.canopyTop, h = max(1, yt - yb)
        let rMax = max(2, s.maxRadius)
        let rings = [6, 4, 3][level], segments = [11, 8, 6][level], clusters = [120, 50, 22][level]
        let grow: Float = [1, 1.55, 2.4][level]
        let l1 = rng.range(0, 2 * .pi), l2 = rng.range(0, 2 * .pi), lobes = rng.range(0.08, 0.14)
        // the canopy's radius at height y and angle a: the silhouette, a few lobes
        func canopyRadius(_ y: Float, _ a: Float) -> Float {
            let r = max(s.radius(at: min(yt - 0.5, max(yb, y))), rMax * 0.25)
            return r * (1 + lobes * sin(3 * a + l1 + y * 0.07) + lobes * 0.6 * sin(5 * a + l2))
        }
        // trunk and (near) a few branches into the canopy
        limb(from: SIMD3(0, 0, 0), to: SIMD3(s.offset(at: yb) * 0.3, yb + h * 0.4, 0), radius: s.trunkRadius, s.trunkRadius * 0.55,
             sides: level == 0 ? 6 : (level == 1 ? 4 : 3))
        if level == 0 {
            for b in 0..<3 {
                let a = Float(b) / 3 * 2 * .pi + l1
                let from = SIMD3<Float>(0, yb + h * rng.range(0.05, 0.2), 0)
                let to = SIMD3(cos(a) * rMax * 0.5, yb + h * rng.range(0.35, 0.5), sin(a) * rMax * 0.5)
                limb(from: from, to: to, radius: s.trunkRadius * 0.5, s.trunkRadius * 0.2, sides: 3)
            }
        }
        // the core shell: rings from the canopy's bottom to its top, inside the clusters, closed at both poles
        var grid: [[SIMD3<Float>]] = []
        for i in 0...rings {
            let f = Float(i) / Float(rings)
            let y = yb + h * (0.06 + 0.88 * f)
            let pole = powf(max(0, sin(.pi * f)), 0.45)
            grid.append((0...segments).map { j in
                let a = Float(j % segments) / Float(segments) * 2 * .pi
                let r = canopyRadius(y, a) * 0.66 * pole
                return SIMD3(cos(a) * r + s.offset(at: y) * 0.5, y, sin(a) * r)
            })
        }
        for i in 0..<rings {
            for j in 0..<segments {
                func v(_ p: SIMD3<Float>) -> RHLETreeMeshVertex {
                    shellVertex(p, normal: volumeNormal(p), card: .zero, ao: 0.55, kind: RHLETreeMeshVertex.coreShell, seed: 0)
                }
                quad(v(grid[i][j]), v(grid[i][j + 1]), v(grid[i + 1][j + 1]), v(grid[i + 1][j]))
            }
        }
        // leaf clusters through the canopy's outer layer (by area: more where it is wide), a few deeper in
        var placed = 0, tries = 0
        while placed < clusters && tries < clusters * 20 {
            tries += 1
            let y = rng.range(yb + h * 0.03, yt - h * 0.03)
            let a = rng.range(0, 2 * .pi)
            let r = canopyRadius(y, a)
            guard rng.unit() < r / rMax else { continue }
            placed += 1
            let depthF = rng.unit() < 0.18 ? rng.range(0.5, 0.75) : rng.range(0.78, 0.98)
            let centre = SIMD3(cos(a) * r * depthF + s.offset(at: y) * 0.5, y, sin(a) * r * depthF)
            // big clusters keep the texture's own leaf clumps readable up close; they stay inside the canopy's outline
            let half = min(rMax * rng.range(0.16, 0.24) * grow, max(rMax * 0.12, r * 1.04 - simd_length(SIMD2(centre.x, centre.z))))
            cluster(at: centre, half: half, ao: 0.03 + 0.5 * depth(centre), seed: rng.unit(), kind: RHLETreeMeshVertex.leafCluster,
                    texelScale: 1.4)   // the texture's clumps a little finer than the game's card: crisp up close
        }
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

    init?(device: MTLDevice, shape: RHLEForestCatalog.Shape, silhouette s: RHLETreeSilhouette, seed: UInt64, revolved: Bool = false,
          texel: @escaping (SIMD3<Float>, Bool) -> SIMD2<Float>) {
        self.shape = shape; silhouette = s
        var out: [Float] = []
        var ranges: [[(Int, Int)]] = []
        var builder = RHLETreeMeshBuilder(shape: shape, silhouette: s, texel: texel)
        builder.revolved = revolved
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
    private var cache: (frame: RHLEFrame, key: UInt64, result: RHLEForestFrame)?
    /// The sun (the look's venue) and the dither's frame number.
    var sunDirection = SIMD3<Float>(0.40, 0.70, 0.35)
    var sunColor = SIMD3<Float>(1.0, 0.85, 0.65)
    var frameNumber = 0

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
        let sp = RHLEForestSpecies(device: device, shape: shape, silhouette: sil, seed: key, revolved: true, texel: { p, trunk in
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

    /// A wall's tree species: `shape` trees as tall as the strip's canopy line, textured from its foliage (above the trunks) and
    /// its trunk band.
    func wallSpecies(_ key: UInt64, shape: RHLEForestCatalog.Shape, frame f: RHLEFrame, texture i: Int) -> RHLEForestSpecies? {
        let k = key ^ 0x5157A11
        if let s = species[k] { return s }
        let info = f.textures[i]
        guard let px = f.decodedPixels(i), px.count >= info.w * info.h * 4 else { return nil }
        let strip = RHLETreeSilhouette(rgba: px, width: info.w, height: info.h)
        let line = max(8, strip.canopyLine)
        let sil = RHLETreeSilhouette(wallTreeOf: shape, width: info.w, height: line)
        let w = Float(info.w)
        let sp = RHLEForestSpecies(device: device, shape: shape, silhouette: sil, seed: key, texel: { p, trunk in
            let s = w * 0.5 + RHLEForest.unwrap(p)
            if trunk { return SIMD2(s, min(p.y, line * 0.3)) }
            // the foliage band: from 40% of the canopy line to just under it
            let t = line * 0.4 + (line * 0.55) * min(1, max(0, p.y / line))
            return SIMD2(s, t)
        })
        species[k] = sp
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
        let t0 = CFAbsoluteTimeGetCurrent()
        let out = RHLEForestFrame()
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
                    let tris = stride(from: d.first, to: d.first + d.n - 2, by: 3).map { [vertex($0), vertex($0 + 1), vertex($0 + 2)] }
                    let inverse = f.calls[d.call].mv.inverse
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
                    var modelList: [(RHLETreeModel, Int, RHLETreeModelInstance)] = []   // model, level, instance
                    let yScale = simd_length(SIMD3(M.columns.0.y, M.columns.1.y, M.columns.2.y))
                    func addModel(_ m: RHLETreeModel, _ t: RHLETreeModelInstance, height: Float) {
                        // off screen (the game's view, a margin for the shadows and the widescreen placement): not drawn
                        let mid = SIMD3(t.base.x, t.base.y, t.base.z) + SIMD3(t.axisY.x, t.axisY.y, t.axisY.z) * 0.5
                        let c = M * SIMD4(mid, 1)
                        let reach = height * 0.8 * yScale
                        if c.w + reach < 0 || c.x - reach > c.w * 1.6 || c.x + reach < -c.w * 1.6 || c.y - reach > c.w * 1.3 || c.y + reach < -c.w * 1.3 { return }
                        let size = lodSize(SIMD3(t.base.x, t.base.y, t.base.z), height: height)
                        var level = 2
                        if size > RHLEForest.modelNear { level = 0 } else if size > RHLEForest.modelFar { level = 1 }
                        var fade: Float = 1
                        if level < 2 {
                            let x = log(size / (level == 0 ? RHLEForest.modelNear : RHLEForest.modelFar)) / log(RHLEForest.lodBand)
                            if x < 1 { fade = max(0, x) }
                        }
                        if RHLEForest.debugModels {
                            let top = M * SIMD4(SIMD3(t.base.x, t.base.y, t.base.z) + SIMD3(t.axisY.x, t.axisY.y, t.axisY.z), 1)
                            let foot = M * SIMD4(SIMD3(t.base.x, t.base.y, t.base.z), 1)
                            FileHandle.standardError.write(Data(String(format: "[trees] %@ key %016llX level %d height %.0f foot %.2f,%.2f top %.2f,%.2f target %.2f %.2f %.2f\n",
                                m.id, f.textures[ti].key, level, height, foot.x / foot.w, foot.y / foot.w, top.x / top.w, top.y / top.w,
                                t.foliage.x, t.foliage.y, t.foliage.z).utf8))
                        }
                        // a tree the camera passes through or under (its crown reaches the eye: the game's card was beside the view
                        // or off it) dissolves away: its leaves would hang dark and torn across the top and sides of the picture
                        let crown = m.crownRadius * simd_length(SIMD3(t.axisX.x, t.axisX.y, t.axisX.z))
                        let toEye = SIMD2(cam.eye.x - t.base.x, cam.eye.z - t.base.z)
                        let clearance = (simd_length(toEye) - crown * 1.1) / (crown * 0.6)
                        if clearance <= 0 { return }
                        if clearance < 1 {
                            var a = t; a.axisX.w = clearance * fade; modelList.append((m, level, a))
                            return
                        }
                        var a = t; a.axisX.w = fade; modelList.append((m, level, a))
                        if fade < 1 { var b = t; b.axisX.w = fade + 2; modelList.append((m, level + 1, b)) }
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
                                    addModel(m, RHLEForest.modelInstance(m, base: foot, up: up, height: height, width: width,
                                                                         angle: rng.range(0, 2 * .pi), seed: rng.unit(), palette: pal,
                                                                         bottom: c.bottom, top: c.top), height: height)
                                    continue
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
                        if let lib = modelLibrary, !modelIds.isEmpty,
                           let pal = palette(f.textures[ti].key, frame: f, texture: ti, band: band) {
                            for q in RHLEForest.wallColumns(quads, among: wallColumns) {
                                if RHLEForest.debugModels {
                                    let pts = [q.bottom[0], q.bottom[1], q.top[0], q.top[1]].map { M * SIMD4($0.world, 1) }
                                    FileHandle.standardError.write(Data(String(format: "[trees] wall key %016llX draw %d quads %d corners %@ t %.1f..%.1f / %.1f..%.1f band %.1f texH %d\n",
                                        f.textures[ti].key, i, quads.count, pts.map { String(format: "%.2f,%.2f", $0.x / $0.w, $0.y / $0.w) }.joined(separator: " "),
                                        q.tBottom[0], q.tTop[0], q.tBottom[1], q.tTop[1], band, f.textures[ti].h).utf8))
                                }
                                wallTrees(q, all: wallColumns, ids: modelIds, farIds: lib.wallsFar[f.textures[ti].key] ?? [], library: lib, palette: pal, inverse: inverse, entry: entry, eye: cam.eye) { m, t, h in
                                    addModel(m, t, height: h)
                                }
                            }
                            var plan = RHLEForestDrawPlan(uniforms: u, batches: [], wall: true, instances: 0)
                            // the strip's dense body kept to the trunks under the front row's crowns (a third of its canopy band: a
                            // strip seen close is thousands of units tall, and more of it shows as the flat strip between the crowns),
                            // darker toward its ragged top; the model trees' crowns make the skyline above it
                            plan.uniforms.strip = SIMD4(band * 0.32, band * 0.08, 0.45, 0)
                            plan.understory = true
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
                    modelList.sort { ($0.0.id, $0.1) < ($1.0.id, $1.1) }
                    var modelBatches: [RHLETreeModelBatch] = []
                    for (m, level, inst) in modelList {
                        if let last = modelBatches.last, last.model === m, last.level == level {
                            modelBatches[modelBatches.count - 1].instanceCount += 1
                        } else {
                            modelBatches.append(RHLETreeModelBatch(model: m, level: level, firstInstance: modelInstances.count, instanceCount: 1))
                        }
                        modelInstances.append(inst)
                    }
                    out.plans[i]?.modelBatches = modelBatches
                    out.plans[i]?.instances = list.count + modelList.count
                }
            }
        }
        if RHLEForest.debugModels {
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
            quads.append(WallQuad(bottom: [endA[0], endB[0]], top: [endA[1], endB[1]],
                                  tBottom: [texel(endA[0].st).y, texel(endB[0].st).y], tTop: [texel(endA[1].st).y, texel(endB[1].st).y]))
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

    /// Four staggered rows of trees along and behind a wall quad, about as tall as the strip's top with a varied crown line,
    /// tapering at an end no other quad continues.
    func growWall(_ q: WallQuad, all: [WallQuad], species sp: RHLEForestSpecies, line: Float, textureHeight: Float, inverse: simd_float4x4, entry: Int64,
                  eye: SIMD3<Float>, add: (RHLEForestSpecies, UInt64, RHLETreeInstance, Float) -> Void) {
        // the canopy line's point at each end (between the end's bottom and top corners by texel t)
        func canopy(_ e: Int) -> SIMD3<Float> {
            let span = q.tTop[e] - q.tBottom[e]
            // the strip's visible top: its canopy line, or its top edge when it repeats the texture above it
            let top = q.tTop[e] > textureHeight ? q.tTop[e] : min(line, q.tTop[e])
            let f = span > 1e-3 ? (top - q.tBottom[e]) / span : 1
            return q.bottom[e].world + (q.top[e].world - q.bottom[e].world) * f
        }
        let a = q.bottom[0].world, b = q.bottom[1].world
        let ha = simd_distance(canopy(0), a), hb = simd_distance(canopy(1), b)
        let along = b - a
        let length = simd_length(SIMD2(along.x, along.z))
        guard length > 1, ha + hb > 1 else { return }
        var behind = simd_normalize(SIMD3(-along.z, 0, along.x))
        let mid = (a + b) / 2
        if simd_dot(behind, mid - eye) < 0 { behind = -behind }
        // ends: joined when another quad shares that end's bottom corner (or did once: joinedEnds)
        let modelA = RHLEForest.modelKey(q.bottom[0].gameWorld, inverse: inverse), modelB = RHLEForest.modelKey(q.bottom[1].gameWorld, inverse: inverse)
        let keyA = SIMD4(modelA, Int32(truncatingIfNeeded: entry)), keyB = SIMD4(modelB, Int32(truncatingIfNeeded: entry))
        func joined(_ e: Int, _ key: SIMD4<Int32>) -> Bool {
            if joinedEnds.contains(key) { return true }
            let p = q.bottom[e].world
            let hit = all.contains { o in
                (o.bottom[0].world != q.bottom[0].world || o.bottom[1].world != q.bottom[1].world) &&
                (simd_distance(o.bottom[0].world, p) < 2 || simd_distance(o.bottom[1].world, p) < 2)
            }
            if hit { joinedEnds.insert(key) }
            return hit
        }
        let openA = !joined(0, keyA), openB = !joined(1, keyB)
        let meanH = (ha + hb) / 2
        let spacing = meanH * 0.25
        let count = max(1, Int((length / spacing).rounded()))
        let quadSeed = RHLEForestRandom.hash([entry, Int64(modelA.x), Int64(modelA.y), Int64(modelA.z), Int64(modelB.x), Int64(modelB.y), Int64(modelB.z)])
        let rows: [(depth: Float, stagger: Float, height: ClosedRange<Float>)] =
            [(-0.06, 0.0, 0.90...1.10), (0.20, 0.5, 1.02...1.26), (0.46, 0.25, 1.10...1.36), (0.75, 0.75, 1.15...1.42)]
        let topA = q.top[0].rgba, topB = q.top[1].rgba, botA = q.bottom[0].rgba, botB = q.bottom[1].rgba
        for (r, row) in rows.enumerated() {
            for k in 0..<count {
                var rng = RHLEForestRandom(RHLEForestRandom.hash([Int64(bitPattern: quadSeed), Int64(r), Int64(k)]))
                let u = min(1, max(0, (Float(k) + 0.5 + row.stagger - 0.25 + rng.range(-0.3, 0.3)) / Float(count)))
                let ground = a + (b - a) * u
                let hc = ha + (hb - ha) * u
                // the crown line: a slow wave along the wall (model space, continuous across quads) and each tree's own height
                let gm = inverse * SIMD4(q.bottom[0].gameWorld + (q.bottom[1].gameWorld - q.bottom[0].gameWorld) * u, 1)
                let wave = 0.5 + 0.5 * (0.6 * sin(gm.x * 0.0011 + gm.z * 0.0007 + 1.7) + 0.4 * sin(gm.x * 0.0029 - gm.z * 0.0023 + 0.3))
                var h = hc * rng.range(row.height.lowerBound, row.height.upperBound) * (0.86 + 0.28 * wave)
                // an open end: the rows shrink over the last 1.6 trees' heights, the back rows first
                let fromA = u * length, fromB = (1 - u) * length
                var taper: Float = 1
                if openA { taper = min(taper, fromA / (meanH * (0.8 + 0.35 * Float(r)))) }
                if openB { taper = min(taper, fromB / (meanH * (0.8 + 0.35 * Float(r)))) }
                taper = max(0, min(1, taper))
                if taper < 0.25 { continue }
                h *= 0.45 + 0.55 * taper * taper * (3 - 2 * taper)
                let depth = row.depth * meanH + rng.range(-0.06, 0.06) * meanH
                let base = ground + behind * depth + simd_normalize(along) * rng.range(-0.1, 0.1) * spacing
                let scale = h / max(1, sp.silhouette.canopyTop)
                let wScale = scale * rng.range(0.85, 1.15)
                let yaw = rng.range(0, 2 * .pi)
                var inst = RHLETreeInstance()
                inst.base = SIMD4(base, rng.unit())
                inst.axisX = SIMD4(cos(yaw) * wScale, 0, sin(yaw) * wScale, 0)
                inst.axisY = SIMD4(0, scale, 0, 0)
                inst.axisZ = SIMD4(-sin(yaw) * wScale, 0, cos(yaw) * wScale, 0)
                inst.colourBottom = botA + (botB - botA) * u
                inst.colourTop = topA + (topB - topA) * u
                inst.canopy = sp.canopy
                add(sp, rng.next() >> 8, inst, h)
            }
        }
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
