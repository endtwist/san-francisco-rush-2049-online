// RenderHLE — model trees (high quality; NOT the N64's look; view only).
//
// When the resources folder or the remaster pack holds models/trees/trees.json (tools/remaster/tree_models.py), the game trees
// whose texture it maps are drawn as those 3D models, and its mapped forest walls as rows of them:
//  - a game tree (its crossed cards, RHLEForest.prepare) becomes one model at the cards' trunk, as tall as the art's canopy top
//    and as wide as its canopy (within 0.75..1.35 of the model's own proportions), turned and chosen by a seed from its model
//    position;
//  - a wall strip becomes 3 staggered rows of trees standing along and behind it (taller further back, open ends tapering), the
//    strip itself cut down to a dark understory at their feet.
// Colour: each model's foliage and bark texels are scaled toward the species' own palette (the mean colour of the art's canopy
// and trunk texels: the pack's 128 px Dreamcast art when there is one), then by the game's vertex colours (its light and fog),
// then lit by the look's sun with the model's normals (foliage bent toward the crown's sphere, darker inside it).
// Levels: LOD0 (the model), LOD1 (simplified), and far away an impostor: 8 views baked round the trunk (colour, normal, foliage
// mask), the two nearest the eye dithered per pixel. Levels and views cross-fade by a per-frame dither that TAA resolves. The
// trees are static: their motion vectors are the camera's alone. Instanced: one draw per model, level and material.

import Foundation
import Metal
import simd

/// One tree model of the pack: its two meshes with their materials, the impostor atlases and the sizes tree_models.py measured.
final class RHLETreeModel {
    struct Part {
        let vertices: MTLBuffer
        let indices: MTLBuffer?
        let count: Int                 // indices (indexed) or vertices
        let texture: MTLTexture?
        let foliage: Bool
    }
    let id: String
    let lods: [[Part]]
    let triangles: [Int]
    /// The widest vertex from the trunk, the lowest foliage (model units: the model is 1 tall), and the crown's visible radius
    /// (85% of the foliage vertices are nearer the trunk: stray twigs do not count when fitting the game's canopy width).
    let radius: Float, crownBottom: Float, crownRadius: Float
    let impostorColor: MTLTexture, impostorNormal: MTLTexture
    /// The impostor tile's side and its bottom (model units).
    let impostorSize: Float, impostorBottom: Float
    /// Trunk and foliage in one texture (no bark material): bark is told from foliage per texel (browner than green).
    var mixed: Bool { !lods[0].contains { !$0.foliage } }
    /// The mean colour of the foliage and bark texels (stored values, 0..1).
    let foliageMean: SIMD3<Float>, barkMean: SIMD3<Float>

    init(id: String, lods: [[Part]], triangles: [Int], radius: Float, crownBottom: Float, crownRadius: Float, impostorColor: MTLTexture,
         impostorNormal: MTLTexture, impostorSize: Float, impostorBottom: Float, foliageMean: SIMD3<Float>, barkMean: SIMD3<Float>) {
        self.id = id; self.lods = lods; self.triangles = triangles; self.radius = radius; self.crownBottom = crownBottom
        self.crownRadius = crownRadius
        self.impostorColor = impostorColor; self.impostorNormal = impostorNormal
        self.impostorSize = impostorSize; self.impostorBottom = impostorBottom
        self.foliageMean = foliageMean; self.barkMean = barkMean
    }
}

/// The pack's models/trees/: trees.json, its models loaded on first use, and the game textures it maps to them.
final class RHLETreeModelLibrary {
    let folder: URL
    let device: MTLDevice
    /// Tree texture key -> model ids; forest strip key -> the ids of its rows' trees, and of its back row's (if not the same).
    let trees: [UInt64: [String]], walls: [UInt64: [String]], wallsFar: [UInt64: [String]]
    private let entries: [String: [String: Any]]
    private var loaded: [String: RHLETreeModel?] = [:]

    init?(folder: URL, device: MTLDevice) {
        guard let data = try? Data(contentsOf: folder.appendingPathComponent("trees.json")),
              let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let models = json["models"] as? [String: [String: Any]] else { return nil }
        func keys(_ table: Any?) -> [UInt64: [String]] {
            var out: [UInt64: [String]] = [:]
            for (k, v) in (table as? [String: [String]]) ?? [:] { if let key = UInt64(k, radix: 16) { out[key] = v.filter { models[$0] != nil } } }
            return out
        }
        self.folder = folder; self.device = device; entries = models
        trees = keys(json["trees"]); walls = keys(json["walls"]); wallsFar = keys(json["walls_far"])
    }

    func model(_ id: String) -> RHLETreeModel? {
        if let m = loaded[id] { return m }
        let m = load(id)
        loaded[id] = m
        if m == nil { FileHandle.standardError.write(Data("[trees] \(folder.path): model \(id) did not load\n".utf8)) }
        return m
    }

    private func load(_ id: String) -> RHLETreeModel? {
        guard let e = entries[id], let lodFiles = e["lods"] as? [String], lodFiles.count >= 2,
              let materials = e["materials"] as? [String: [String: Any]], let imp = e["impostor"] as? [String: Any],
              let impColor = imp["color"] as? String, let impNormal = imp["normal"] as? String,
              let colorTex = RHLETreeModelLibrary.texture(folder.appendingPathComponent(impColor), device: device, keepCoverage: true),
              let normalTex = RHLETreeModelLibrary.texture(folder.appendingPathComponent(impNormal), device: device, keepCoverage: false)
        else { return nil }
        func float(_ v: Any?) -> Float { (v as? NSNumber)?.floatValue ?? 0 }
        var textures: [String: (MTLTexture?, Bool)] = [:]
        var foliage = SIMD3<Float>(), bark = SIMD3<Float>(), nf: Float = 0, nb: Float = 0
        for (name, m) in materials {
            // bark by name (a bark texture can carry alpha), else what tree_models.py measured
            let barkName = name.range(of: "bark|wood|trunk", options: [.regularExpression, .caseInsensitive]) != nil
            let isFoliage = !barkName && ((m["foliage"] as? Bool) ?? false)
            let tex = (m["texture"] as? String).flatMap {
                RHLETreeModelLibrary.texture(folder.appendingPathComponent($0), device: device, keepCoverage: isFoliage)
            }
            textures[name] = (tex, isFoliage)
            let mean = (m["mean"] as? [NSNumber])?.map { $0.floatValue } ?? [0.5, 0.5, 0.5]
            let weight = max(0.01, float(m["coverage"]))
            if isFoliage { foliage += SIMD3(mean[0], mean[1], mean[2]) * weight; nf += weight }
            else { bark += SIMD3(mean[0], mean[1], mean[2]) * weight; nb += weight }
        }
        var lods: [[RHLETreeModel.Part]] = []
        var triangles: [Int] = []
        for file in lodFiles.prefix(2) {
            guard let glb = try? RHLEModelLibrary.loadGLB(url: folder.appendingPathComponent(file), device: device, name: id) else { return nil }
            var parts: [RHLETreeModel.Part] = []
            var tris = 0
            for p in glb.primitives {
                let (tex, isFoliage) = textures[p.material] ?? (nil, false)
                let count = p.indices != nil ? p.indexCount : p.vertexCount
                parts.append(RHLETreeModel.Part(vertices: p.vertices, indices: p.indices, count: count, texture: tex, foliage: isFoliage))
                tris += count / 3
            }
            // bark first, then the cut-out foliage
            lods.append(parts.sorted { !$0.foliage && $1.foliage })
            triangles.append(tris)
        }
        // the crown's visible radius, from LOD0's foliage vertices
        var distances: [Float] = []
        for part in lods[0] where part.foliage {
            let n = part.vertices.length / MemoryLayout<RHLEModelVertex>.stride
            let v = part.vertices.contents().bindMemory(to: RHLEModelVertex.self, capacity: n)
            for k in stride(from: 0, to: n, by: max(1, n / 2000)) { distances.append(simd_length(SIMD2(v[k].px, v[k].pz))) }
        }
        distances.sort()
        let radius = max(0.05, float(e["radius"]))
        let crownRadius = distances.isEmpty ? radius : max(0.05, distances[distances.count * 85 / 100])
        return RHLETreeModel(id: id, lods: lods, triangles: triangles, radius: radius,
                             crownBottom: float(e["crown_bottom"]), crownRadius: crownRadius, impostorColor: colorTex, impostorNormal: normalTex,
                             impostorSize: max(0.1, float(imp["size"])), impostorBottom: float(imp["bottom"]),
                             foliageMean: nf > 0 ? foliage / nf : SIMD3(0.3, 0.45, 0.2), barkMean: nb > 0 ? bark / nb : SIMD3(0.35, 0.27, 0.2))
    }

    /// A PNG as a mipmapped RGBA8 texture. `keepCoverage`: each level's alpha is scaled so that as many texels pass the 0.5
    /// cut as in the full image (cut-out foliage keeps its density far away instead of thinning out).
    static func texture(_ url: URL, device: MTLDevice, keepCoverage: Bool) -> MTLTexture? {
        guard let img = RHLEImage.loadPNG(url), img.w > 0, img.h > 0 else { return nil }
        var w = img.w, h = img.h, px = img.rgba
        let levels = Int(log2(Double(max(w, h)))) + 1
        let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: w, height: h, mipmapped: true)
        d.usage = .shaderRead
        guard let t = device.makeTexture(descriptor: d) else { return nil }
        func coverage(_ p: [UInt8], scale: Float) -> Float {
            var n = 0
            for i in stride(from: 3, to: p.count, by: 4) where Float(p[i]) * scale >= 127.5 { n += 1 }
            return Float(n) / Float(max(1, p.count / 4))
        }
        let target = coverage(px, scale: 1)
        for level in 0..<min(levels, t.mipmapLevelCount) {
            if level > 0 {
                let nw = max(1, w / 2), nh = max(1, h / 2)
                var next = [UInt8](repeating: 0, count: nw * nh * 4)
                for y in 0..<nh {
                    for x in 0..<nw {
                        for c in 0..<4 {
                            var sum = 0
                            for (dx, dy) in [(0, 0), (1, 0), (0, 1), (1, 1)] {
                                sum += Int(px[(min(h - 1, y * 2 + dy) * w + min(w - 1, x * 2 + dx)) * 4 + c])
                            }
                            next[(y * nw + x) * 4 + c] = UInt8((sum + 2) / 4)
                        }
                    }
                }
                if keepCoverage && target > 0 && target < 1 {
                    var lo: Float = 0.5, hi: Float = 4
                    for _ in 0..<10 { let mid = (lo + hi) / 2; if coverage(next, scale: mid) < target { lo = mid } else { hi = mid } }
                    let s = (lo + hi) / 2
                    for i in stride(from: 3, to: next.count, by: 4) { next[i] = UInt8(min(255, Float(next[i]) * s + 0.5)) }
                }
                px = next; w = nw; h = nh
            }
            px.withUnsafeBytes { t.replace(region: MTLRegionMake2D(0, 0, w, h), mipmapLevel: level, withBytes: $0.baseAddress!, bytesPerRow: w * 4) }
        }
        return t
    }
}

/// One model tree to draw (RHLEForestModels.shaderSource RHLETreeModelInstance, 8 float4).
struct RHLETreeModelInstance {
    var base = SIMD4<Float>()                  // the trunk's foot (world), a seed
    var axisX = SIMD4<Float>()                 // the model's x in the world (scaled), w: the level fade
    var axisY = SIMD4<Float>()                 // its y (up; the tree's height), w: the crown's bottom (model units)
    var axisZ = SIMD4<Float>()                 // its z, w: the model's radius (model units)
    var foliage = SIMD4<Float>(0.3, 0.45, 0.2, 0.4)   // the foliage's palette colour, w: the model's mean foliage brightness
    var bark = SIMD4<Float>(0.36, 0.28, 0.2, 0.3)     // the bark's palette colour, w: the model's mean bark brightness
    var colourBottom = SIMD4<Float>(1, 1, 1, 1), colourTop = SIMD4<Float>(1, 1, 1, 1)   // the game's vertex colours
}

/// A batch of model trees: one model at one level (0 LOD0, 1 LOD1, 2 impostor).
struct RHLETreeModelBatch {
    var model: RHLETreeModel
    var level: Int
    var firstInstance: Int, instanceCount: Int
    var shadowCount: Int   // the first shadowCount instances cast a shadow (RHLEForest.modelShadowRadius)
}

/// The palette a model tree is tinted toward: the mean foliage and bark colours of the game's art.
struct RHLETreePalette {
    var foliage: SIMD3<Float>, bark: SIMD3<Float>

    /// From an image whose rows run from the ground up: bark is the opaque texels below the first row at least 40% as wide as the
    /// widest, foliage those from it up, bark brown at those texels' brightness. A wall strip (`band`: its first row with sky):
    /// foliage from 55% of the band up, and its bark at the foliage's brightness.
    init(rgba: [UInt8], width w: Int, height h: Int, band: Float? = nil) {
        var counts = [Int](repeating: 0, count: h)
        for y in 0..<h { for x in 0..<w where rgba[(y * w + x) * 4 + 3] >= 128 { counts[y] += 1 } }
        let widest = counts.max() ?? 0
        let canopyRow = band.map { Int($0 * 0.55) } ?? (counts.firstIndex { Float($0) >= Float(widest) * 0.4 } ?? 0)
        var f = SIMD3<Float>(), b = SIMD3<Float>(), nf: Float = 0, nb: Float = 0
        for y in 0..<h {
            for x in 0..<w {
                let i = (y * w + x) * 4
                guard rgba[i + 3] >= 128 else { continue }
                let c = SIMD3(Float(rgba[i]), Float(rgba[i + 1]), Float(rgba[i + 2])) / 255
                if y >= canopyRow { f += c; nf += 1 } else { b += c; nb += 1 }
            }
        }
        foliage = nf > 0 ? f / nf : SIMD3(0.3, 0.45, 0.2)
        // bark: always brown, at the brightness of the art's trunk texels (low leaves in the art's trunk rows made it green)
        let brown = SIMD3<Float>(0.36, 0.28, 0.2)
        let barkLuma = nb > 0 && band == nil ? RHLETreePalette.luma(b / nb) : RHLETreePalette.luma(foliage)
        bark = brown * (barkLuma / RHLETreePalette.luma(brown))
    }

    static func luma(_ c: SIMD3<Float>) -> Float { simd_dot(c, SIMD3(0.3, 0.59, 0.11)) }
    /// The recolouring of a model toward this palette (instance foliage / bark): the palette colour, and the model's mean
    /// brightness its texels are measured against (the shader keeps each texel's brightness relative to that mean).
    func targets(for m: RHLETreeModel) -> (foliage: SIMD4<Float>, bark: SIMD4<Float>) {
        (SIMD4(foliage, max(0.02, RHLETreePalette.luma(m.foliageMean))), SIMD4(bark, max(0.02, RHLETreePalette.luma(m.barkMean))))
    }
}

extension RHLEForest {
    /// Levels by screen height (lodSize): LOD0 above modelNear, LOD1 above modelFar, else the impostor.
    static let modelNear: Float = 0.2, modelFar: Float = 0.06
    /// A model tree whose shadow stays farther than this from the camera (world units, across the ground) casts none: three
    /// quarters of the shadow map's half extent (RHLELook.shadowHalfExtent). A shadow is taken to reach at most modelShadowReach.
    static let modelShadowRadius: Float = 1200, modelShadowReach: Float = 3200
    /// No model tree's foot within this of the track's paths (frame units across the ground, 16 to a game unit: 28 game units; the AI's
    /// route lists run 20-30 game units either side of the minimap's route): half the road and a margin.
    static let roadClearance: Float = 450
    /// No model tree's foot farther than this from the track's paths (frame units: 500 game units): past it a wall is a backdrop the game draws with nothing between
    /// the road and its foot, and its trees would stand at the road's far edge; such a wall keeps the game's strip.
    static let backdropDistance: Float = 8000
    /// A wall tree's height above its strip art's opaque top, at most (a share of that top).
    static let wallCanopyMargin: Float = 1.12

    /// Whether a tree's foot (x, z) may stand there: beside the track, off the road (roadClearance .. backdropDistance from its
    /// paths). Anywhere when the host gave no paths.
    static func besideTrack(_ foot: SIMD2<Float>, _ paths: RHLETrackPathsInView) -> Bool {
        if paths.isEmpty { return true }
        guard let n = paths.nearest(foot, reach: backdropDistance) else { return false }
        return n.distance >= roadClearance
    }

    /// Whether a tree's shadow on the ground (its foot to where the sun puts its top: `up` is the trunk, foot to top, and `sun`
    /// points at the sun) comes within modelShadowRadius of `eye` across the ground (x, z).
    static func shadowNearEye(base: SIMD3<Float>, up: SIMD3<Float>, sun: SIMD3<Float>, eye: SIMD3<Float>) -> Bool {
        let foot = SIMD2(base.x, base.z), top = base + up
        var reach = SIMD2(top.x, top.z) - foot
        if sun.y > 1e-3 { reach -= SIMD2(sun.x, sun.z) * (up.y / sun.y) }
        let length = simd_length(reach)
        if length > modelShadowReach { reach *= modelShadowReach / length }
        let toEye = SIMD2(eye.x, eye.z) - foot
        let along = simd_dot(reach, reach) > 0 ? simd_clamp(simd_dot(toEye, reach) / simd_dot(reach, reach), 0, 1) : 0
        return simd_length(toEye - reach * along) <= modelShadowRadius
    }

    /// A model tree's instance: its foot at `base`, `height` tall along `up`, `width` times its own width, turned by `angle`.
    static func modelInstance(_ m: RHLETreeModel, base: SIMD3<Float>, up: SIMD3<Float>, height: Float, width: Float, angle: Float,
                              seed: Float, palette: RHLETreePalette, bottom: SIMD4<Float>, top: SIMD4<Float>) -> RHLETreeModelInstance {
        let u = simd_normalize(up)
        var x = SIMD3<Float>(cos(angle), 0, sin(angle))
        x = simd_normalize(x - u * simd_dot(x, u))
        let z = simd_cross(x, u)
        let g = palette.targets(for: m)
        var t = RHLETreeModelInstance()
        t.base = SIMD4(base, seed)
        t.axisX = SIMD4(x * height * width, 0)
        t.axisY = SIMD4(u * height, m.crownBottom)
        t.axisZ = SIMD4(z * height * width, m.radius)
        t.foliage = g.foliage; t.bark = g.bark
        t.colourBottom = bottom; t.colourTop = top
        return t
    }

    /// The forest strip's rows of trees along wall quad `q`: 4 rows a crown's reach behind its foot and then (0.1 / 0.32 / 0.55 /
    /// 0.8 of the wall's visible height) x 0.8 further back, trees about the strip's visible height (taller further back, none over
    /// the art's top where it stands and wallCanopyMargin), spaced well inside their crowns' width (dense), each row offset half a
    /// step from the one in front, the back two rows from `farIds` when given; an open end (no quad joined to it) tapers: shorter,
    /// back rows stopping earlier; no tree in front of another strip or within a crown of it. Everything comes from the quad's model
    /// position (the same trees every frame and on every machine).
    /// `canopy(u, halfWidth)`: the strip art's opaque top over u ± halfWidth along the quad, as a share of its height (the quad's
    /// height is not the canopy line: a strip's quad can reach far above its trees, into transparent rows).
    func wallTrees(_ q: WallQuad, all: [WallQuad], ids: [String], farIds: [String], library: RHLETreeModelLibrary, palette: RHLETreePalette,
                   inverse: simd_float4x4, entry: Int64, eye: SIMD3<Float>, paths: RHLETrackPathsInView,
                   canopy: (Float, Float) -> Float,
                   add: (RHLETreeModel, RHLETreeModelInstance, Float, Int) -> Void) -> WallTreesResult {
        let a = q.bottom[0].world, b = q.bottom[1].world
        let along = b - a
        let length = simd_length(SIMD2(along.x, along.z))
        let quadHeight = (simd_distance(q.top[0].world, a) + simd_distance(q.top[1].world, b)) / 2
        // the rows are sized by the strip's visible height: its art's highest opaque top along the quad
        let visible = stride(from: Float(0.05), to: 1, by: 0.1).map { canopy($0, 0.05) }.max() ?? 1
        let height = quadHeight * visible
        guard length > 1, height > 1 else { return WallTreesResult(turnedAway: 0, isolated: false) }
        let modelA = RHLEForest.modelKey(q.bottom[0].gameWorld, inverse: inverse), modelB = RHLEForest.modelKey(q.bottom[1].gameWorld, inverse: inverse)
        let quadSeed = RHLEForestRandom.hash([entry, Int64(modelA.x), Int64(modelA.y), Int64(modelA.z), Int64(modelB.x), Int64(modelB.y), Int64(modelB.z)])
        // the strip's back: away from the face the game draws (it culls a strip's back faces, so the face seen is its front: toward
        // the road it lines, even where the nearest stretch of track is behind it), decided once and kept
        var behind = simd_normalize(SIMD3(-along.z, 0, along.x))
        if let side = wallSides[quadSeed] { behind *= side } else {
            let mid = (a + b) / 2
            let front = simd_dot(q.face, eye - mid) >= 0 ? q.face : -q.face
            let side: Float = simd_dot(behind, front) > 0 ? -1 : 1
            wallSides[quadSeed] = side
            behind *= side
        }
        // an end another column (of any wall draw) continues from: within a few units across the ground (stacked or stepped
        // strips meet at different heights)
        func joined(_ p: SIMD3<Float>) -> Bool {
            func near(_ o: SIMD3<Float>) -> Bool { simd_distance(SIMD2(o.x, o.z), SIMD2(p.x, p.z)) < 4 }
            return all.contains { o in (o.bottom[0].world != a || o.bottom[1].world != b) && (near(o.bottom[0].world) || near(o.bottom[1].world)) }
        }
        let openA = !joined(a), openB = !joined(b)
        let up = simd_normalize((q.top[0].world - a + q.top[1].world - b) / 2)
        let near = ids.compactMap { library.model($0) }
        let far = farIds.compactMap { library.model($0) }
        guard !near.isEmpty else { return WallTreesResult(turnedAway: 0, isolated: openA && openB) }
        var placed = 0, outside = 0, tapered = 0, turnedAway = 0
        defer {
            if RHLEForest.debugModels {
                let mid = (a + b) / 2
                FileHandle.standardError.write(Data(String(format: "[trees] wall quad length %.0f height %.0f (quad %.0f) open %d%d placed %d outside %d tapered %d turned away %d behind-away %.2f eye-dist %.0f\n",
                    length, height, quadHeight, openA ? 1 : 0, openB ? 1 : 0, placed, outside, tapered, turnedAway,
                    simd_dot(behind, simd_normalize(SIMD3(mid.x - eye.x, 0, mid.z - eye.z))), simd_length(SIMD2(mid.x - eye.x, mid.z - eye.z))).utf8))
            }
        }
        for row in 0..<4 {
            let models = row >= 2 && !far.isEmpty ? far : near
            var rng = RHLEForestRandom(quadSeed &+ UInt64(row) &* 0x9E37)
            let depth = height * [0.1, 0.32, 0.55, 0.8][row]
            let sizes: [(Float, Float)] = [(0.72, 1.0), (0.85, 1.12), (0.95, 1.25), (1.05, 1.4)]
            let step = height * [0.22, 0.24, 0.26, 0.3][row]
            var x = step * (0.5 * Float(row) + rng.range(0, 0.4))
            while x < length {
                let distEnd = min(openA ? x : .infinity, openB ? length - x : .infinity)
                let taperLength = height * (0.6 + 0.5 * Float(row))
                let taper = distEnd.isInfinite ? 1 : min(1, distEnd / taperLength)
                let m = models[Int(rng.next() % UInt64(models.count))]
                var h = height * rng.range(sizes[row].0, sizes[row].1) * (0.55 + 0.45 * taper)
                // no taller than the strip's art where the tree stands, and a margin (the strip is what the game shows: the
                // buildings and landmarks above it stay in sight)
                let u = x / length
                let heightHere = simd_distance(q.top[0].world, a) * (1 - u) + simd_distance(q.top[1].world, b) * u   // a trapezoid's
                h = min(h, heightHere * canopy(u, m.crownRadius * h * 0.5 / length) * RHLEForest.wallCanopyMargin)
                // the far rows' ready-made trees are slim: wider, so their crowns meet
                let angle = rng.range(0, 2 * .pi), width = rng.range(0.9, 1.12) * (row >= 2 && !far.isEmpty ? 1.4 : 1), seed = rng.unit()
                let lateral = rng.range(-0.08, 0.08) * height
                // at an open end the crown stays mostly inside the strip: past its end the strip no longer hides the trunk
                // and the leaves would float against the sky (a 40% overhang is the crown's thin edge; a tall, narrow strip
                // piece still gets its trees, or its understory shows bare)
                let crown = m.crownRadius * h * width * 0.6
                let inside = (!openA || x >= crown) && (!openB || x <= length - crown)
                if !inside { outside += 1 } else if !(row == 0 || taper > 0.3) { tapered += 1 }
                // where the strip's art is clear (a gap in its trees) or low, no tree
                if inside && (row == 0 || taper > 0.3) && h > height * 0.25 {
                    placed += 1
                    // the whole crown behind the strip: what the game stands in front of the strip (a building against it)
                    // stays in front of the trees
                    let crownReach = m.crownRadius * h * width
                    let foot = a + along * u + behind * (crownReach + max(0, depth * 0.8 + lateral)) - up * (0.04 * h)
                    // and behind every strip near it, not only its own: past a bend of the wall a row would stand in front of
                    // the next strip, and of what the game puts in the bend
                    if RHLEForest.standsBeforeStrip(foot, own: q, all: all, eye: eye, clearance: crownReach, reach: height * 1.2 + crownReach) {
                        turnedAway += 1; x += step * rng.range(0.7, 1.3); continue
                    }
                    // behind the strip means no nearer the road than the strip: a row that reaches round a curve toward the
                    // track (or across it) is cut there
                    if !paths.isEmpty {
                        let strip = a + along * u
                        let stripRoad = paths.nearest(SIMD2(strip.x, strip.z), reach: RHLEForest.backdropDistance)?.distance ?? RHLEForest.backdropDistance
                        if paths.nearest(SIMD2(foot.x, foot.z), reach: stripRoad - 50) != nil { turnedAway += 1; x += step * rng.range(0.7, 1.3); continue }
                    }
                    let bottom = q.bottom[0].rgba + (q.bottom[1].rgba - q.bottom[0].rgba) * u
                    let top = q.top[0].rgba + (q.top[1].rgba - q.top[0].rgba) * u
                    let shade = powf(0.9, Float(row))
                    let tint = SIMD4<Float>(shade, shade, shade, 1)
                    add(m, RHLEForest.modelInstance(m, base: foot, up: up, height: h, width: width, angle: angle, seed: seed, palette: palette,
                                                    bottom: bottom * tint, top: top * tint), h, row)
                }
                x += step * rng.range(0.7, 1.3)
            }
        }
        return WallTreesResult(turnedAway: turnedAway, isolated: openA && openB)
    }

    /// What wallTrees did with a column: the trees it turned away (toward the road, in front of another strip), and whether the
    /// column is a piece of strip on its own (neither end joined to another: its rows taper away to a few trees).
    struct WallTreesResult { var turnedAway: Int; var isolated: Bool }

    /// Whether ground point `p` stands in front of a strip column of `all` other than `own`, or less than `clearance` behind it (its
    /// drawn face's side is the front: the game culls a strip's back faces, so that is the side toward the eye), within `reach` of it
    /// and across its length.
    static func standsBeforeStrip(_ p: SIMD3<Float>, own q: WallQuad, all: [WallQuad], eye: SIMD3<Float>, clearance: Float, reach: Float) -> Bool {
        for o in all {
            let a = o.bottom[0].world, b = o.bottom[1].world
            if a == q.bottom[0].world && b == q.bottom[1].world { continue }
            let along = SIMD2(b.x - a.x, b.z - a.z), length = simd_length(along)
            guard length > 1 else { continue }
            let dir = along / length, r = SIMD2(p.x - a.x, p.z - a.z)
            let u = simd_dot(r, dir)
            guard u > 0, u < length else { continue }
            var normal = SIMD2(-dir.y, dir.x)
            let face = SIMD2(o.face.x, o.face.z), toEye = SIMD2(eye.x - (a.x + b.x) / 2, eye.z - (a.z + b.z) / 2)
            let front = simd_dot(face, toEye) >= 0 ? face : -face
            if simd_dot(normal, front) < 0 { normal = -normal }
            let s = simd_dot(r, normal)
            if s > -clearance && s < reach { return true }
        }
        return false
    }

    /// The palette of a tree or strip texture: the replacement art when there is one, else the game's texels (cached by key).
    func palette(_ key: UInt64, frame f: RHLEFrame, texture i: Int, band: Float?) -> RHLETreePalette? {
        if let p = palettes[key] { return p }
        let info = f.textures[i]
        var p: RHLETreePalette?
        if let url = replacement(key), let img = RHLEImage.loadPNG(url) {
            p = RHLETreePalette(rgba: img.rgba, width: img.w, height: img.h, band: band.map { $0 * Float(img.h) / Float(info.h) })
        } else if let px = f.decodedPixels(i), px.count >= info.w * info.h * 4 {
            p = RHLETreePalette(rgba: [UInt8](px), width: info.w, height: info.h, band: band)
        }
        palettes[key] = p
        return p
    }
}

extension RHLERenderer {
    /// The look's shadow pass pipelines of the model trees (vertex function, the alpha-tested fragment).
    func treeModelShadowPipeline(vertex: String) -> MTLRenderPipelineState? {
        let key = "shadow|" + vertex
        if let p = pipelines[key] { return p }
        let d = MTLRenderPipelineDescriptor()
        d.vertexFunction = library.makeFunction(name: vertex)
        d.fragmentFunction = library.makeFunction(name: "rhle_fs_tree_model_shadow")
        d.depthAttachmentPixelFormat = RHLELook.shadowFormat
        let p = try? device.makeRenderPipelineState(descriptor: d)
        pipelines[key] = p
        return p
    }

    /// Draw a plan's model trees: per batch, the meshes' parts (LOD0 / LOD1) or the impostor quads, instanced. `state`: the game
    /// draw's state (fog, alpha cut, look targets); in the look's shadow pass, depth only from the sun.
    func drawTreeModels(_ plan: RHLEForestDrawPlan, forest ff: RHLEForestFrame, state s: DrawState, enc: MTLRenderCommandEncoder) {
        guard let ib = ff.modelInstanceBuffer, !plan.modelBatches.isEmpty else { return }
        var u = plan.uniforms
        enc.setVertexBytes(&u, length: MemoryLayout<RHLEForestU>.stride, index: 1)
        enc.setVertexBuffer(ib, offset: 0, index: 4)
        enc.setFragmentSamplerState(forest.modelSampler, index: 0)
        let shadow = pass == .lookShadow
        for b in plan.modelBatches {
            let impostor = b.level >= 2
            // shadows from the meshes (LOD0 / LOD1) only: an impostor is a far tree whose shadow covers a few texels of the map
            if shadow && (impostor || b.shadowCount == 0) { continue }
            let vertex = impostor ? "rhle_vs_tree_impostor"
                                  : (shadow ? "rhle_vs_tree_model_shadow" : "rhle_vs_tree_model")
            let ps = shadow ? treeModelShadowPipeline(vertex: vertex)
                            : pipeline(fragment: impostor ? "rhle_fs_tree_impostor" : "rhle_fs_tree_model", blend: .opaque, glb: false,
                                       alphaToCoverage: s.alphaToCoverage, writesDepth: s.writesDepth, lookTargets: s.lookTargets, vertex: vertex)
            guard let p = ps else { continue }
            enc.setRenderPipelineState(p)
            if impostor {
                var part = SIMD4<Float>(1, b.model.mixed ? 1 : 0, b.model.impostorSize, b.model.impostorBottom)
                enc.setVertexBytes(&part, length: 16, index: 5)
                enc.setFragmentBytes(&part, length: 16, index: 5)
                enc.setFragmentTexture(b.model.impostorColor, index: 0)
                enc.setFragmentTexture(b.model.impostorNormal, index: 1)
                enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 6, instanceCount: b.instanceCount, baseInstance: b.firstInstance)
                stats.triangles += 2 * b.instanceCount
                continue
            }
            let instances = shadow ? b.shadowCount : b.instanceCount
            for part in b.model.lods[b.level] {
                var info = SIMD4<Float>(part.foliage ? 1 : 0, s.alphaToCoverage ? 1 : 0, b.model.mixed ? 1 : 0, 0)
                enc.setVertexBytes(&info, length: 16, index: 5)
                enc.setFragmentBytes(&info, length: 16, index: 5)
                enc.setVertexBuffer(part.vertices, offset: 0, index: 0)
                enc.setFragmentTexture(part.texture ?? forest.whiteTexture, index: 0)
                if let indices = part.indices {
                    enc.drawIndexedPrimitives(type: .triangle, indexCount: part.count, indexType: .uint32, indexBuffer: indices, indexBufferOffset: 0,
                                              instanceCount: instances, baseVertex: 0, baseInstance: b.firstInstance)
                } else {
                    enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: part.count, instanceCount: instances, baseInstance: b.firstInstance)
                }
                stats.triangles += part.count / 3 * instances
            }
        }
        enc.setVertexBuffer(ring[ringIndex], offset: 0, index: 0)   // the draw-list vertices again
    }
}

extension RHLEForest {
    static let modelShaderSource = """
    // ---- forest: model trees ----
    struct RHLETreeModelInstance { float4 base, axisX, axisY, axisZ, foliage, bark, colourBottom, colourTop; };
    struct RHLETreeModelOut {
        float4 pos [[position]];
        float2 uv;
        float4 shade;
        float3 wpos;
        float3 wnrm;
        float4 lookCur;
        float4 lookPrev;
        float3 crown [[flat]];      // the crown's centre (world)
        float4 target [[flat]];     // the foliage's palette colour, w: the model's mean foliage brightness
        float4 targetBark [[flat]]; // the same for the bark
        float2 crownFade [[flat]];  // the crown's radius (world), the level fade
        float4 views [[flat]];      // impostors: the two nearest views and the blend toward the second
        float3 ax [[flat]];         // impostors: the model's axes (unit, world)
        float3 ay [[flat]];
        float3 az [[flat]];
    };
    static float3 tree_model_world(RHLETreeModelInstance t, float3 p) { return t.base.xyz + t.axisX.xyz * p.x + t.axisY.xyz * p.y + t.axisZ.xyz * p.z; }
    static float3 tree_model_normal(RHLETreeModelInstance t, float3 n) {
        return normalize(t.axisX.xyz * (n.x / dot(t.axisX.xyz, t.axisX.xyz)) + t.axisY.xyz * (n.y / dot(t.axisY.xyz, t.axisY.xyz))
                         + t.axisZ.xyz * (n.z / dot(t.axisZ.xyz, t.axisZ.xyz)));
    }
    static float4 tree_model_clip(float4x4 m, float3 w, constant RHLEForestU &F, constant RHLEViewU &view) {
        float4 c = m * float4(w, 1.0);
        c.x = c.x * F.xform.x + F.xform.y * c.w;
        return rhle_view(c, view);
    }
    // the parts every model tree vertex shares: clip position and motion (static: the camera's alone), colour, crown, gains
    static void tree_model_common(thread RHLETreeModelOut &o, RHLETreeModelInstance t, float3 w, float3 wPrev, float height,
                                  constant RHLEForestU &F, constant RHLEViewU &view) {
        float4 c = tree_model_clip(F.clip, w, F, view);
        o.lookCur = c;
        o.lookPrev = F.xform.z > 0.5 ? tree_model_clip(F.prevClip, wPrev, F, view) : c;
        c.xy += view.jitter.xy * c.w;
        o.pos = c;
        o.wpos = w;
        o.shade = mix(t.colourBottom, t.colourTop, saturate(height));
        o.crown = tree_model_world(t, float3(0.0, (t.axisY.w + 1.0) * 0.5, 0.0));
        o.target = t.foliage;
        o.targetBark = t.bark;
        o.crownFade = float2(max(t.axisZ.w * length(t.axisX.xyz), max((1.0 - t.axisY.w) * 0.5 * length(t.axisY.xyz), 1e-3)), t.axisX.w);
        o.views = float4(0.0);
        o.ax = normalize(t.axisX.xyz); o.ay = normalize(t.axisY.xyz); o.az = normalize(t.axisZ.xyz);
    }

    vertex RHLETreeModelOut rhle_vs_tree_model(const device RHLEGlbIn *mesh [[buffer(0)]], constant RHLEForestU &F [[buffer(1)]],
                                               constant RHLEViewU &view [[buffer(2)]], const device RHLETreeModelInstance *trees [[buffer(4)]],
                                               uint vid [[vertex_id]], uint iid [[instance_id]]) {
        RHLETreeModelOut o;
        RHLETreeModelInstance t = trees[iid];
        float3 p = float3(mesh[vid].pos);
        float3 w = tree_model_world(t, p);
        tree_model_common(o, t, w, w, p.y, F, view);
        o.uv = float2(mesh[vid].uv);
        o.wnrm = tree_model_normal(t, float3(mesh[vid].normal));
        return o;
    }

    // An impostor: a quad standing on the trunk's foot, facing the eye about the tree's axis, size x size model units from
    // `bottom` up (part.zw); the eye's direction picks the two nearest of the 8 baked views (view k seen from (sin a, 0, cos a)
    // in the model's frame, a = k * 45 degrees).
    constant float2 tree_quad[6] = { float2(0.0, 0.0), float2(1.0, 0.0), float2(1.0, 1.0), float2(0.0, 0.0), float2(1.0, 1.0), float2(0.0, 1.0) };
    static float3 tree_impostor_point(RHLETreeModelInstance t, float3 toward, float2 q, float4 part) {
        float3 ay = normalize(t.axisY.xyz);
        float3 e = toward - ay * dot(toward, ay);
        e = dot(e, e) > 1e-8 ? normalize(e) : normalize(t.axisZ.xyz);
        return t.base.xyz + cross(ay, e) * ((q.x - 0.5) * part.z * length(t.axisX.xyz)) + t.axisY.xyz * (part.w + q.y * part.z);
    }
    static float tree_impostor_view(RHLETreeModelInstance t, float3 toward) {
        float a = atan2(dot(toward, normalize(t.axisX.xyz)), dot(toward, normalize(t.axisZ.xyz)));
        return fract(a / 6.2831853 + 1.0) * 8.0;
    }
    vertex RHLETreeModelOut rhle_vs_tree_impostor(constant RHLEForestU &F [[buffer(1)]], constant RHLEViewU &view [[buffer(2)]],
                                                  const device RHLETreeModelInstance *trees [[buffer(4)]], constant float4 &part [[buffer(5)]],
                                                  uint vid [[vertex_id]], uint iid [[instance_id]]) {
        RHLETreeModelOut o;
        RHLETreeModelInstance t = trees[iid];
        float2 q = tree_quad[vid];
        float3 toward = F.eye.xyz - t.base.xyz;
        float3 w = tree_impostor_point(t, toward, q, part);
        float3 wPrev = tree_impostor_point(t, F.prevEye.xyz - t.base.xyz, q, part);   // as it faced the eye 1/60 s earlier
        tree_model_common(o, t, w, wPrev, part.w + q.y * part.z, F, view);
        float f = tree_impostor_view(t, toward);
        float k0 = floor(f);
        o.views = float4(k0, fmod(k0 + 1.0, 8.0), f - k0, 0.0);
        o.uv = float2(q.x, 1.0 - q.y);
        float3 e = toward - o.ay * dot(toward, o.ay);
        o.wnrm = dot(e, e) > 1e-8 ? normalize(e) : o.az;
        return o;
    }

    static void tree_model_dissolve(float4 pos, float fade, constant RHLEForestU &F) {
        // the finer level keeps the pixels whose hash is under the fade, the coarser one (fade + 2) the rest
        float h = look_hash(uint2(pos.xy), uint(F.xform.w));
        if (fade < 1.5 ? h >= fade : h < fade - 2.0) discard_fragment();
    }
    // colour: the texel recoloured toward the species' palette (foliage or bark), the game's vertex colours, the sun; foliage normals
    // bent toward the crown's sphere and darker inside it. `n` comes back as lit (the look's normal target).
    static float3 tree_model_lit(RHLETreeModelOut in, float3 albedo, thread float3 &n, float foliage, constant RHLEForestU &F) {
        float3 toCentre = in.wpos - in.crown;
        float dist = length(toCentre) / in.crownFade.x;
        float3 sphere = dist > 1e-4 ? toCentre / (dist * in.crownFade.x) : float3(0.0, 1.0, 0.0);
        n = normalize(mix(n, sphere, 0.6 * foliage));
        float ao = mix(1.0, mix(0.8, 1.1, saturate(dist)), foliage);
        float3 L = F.sun.xyz;
        float diffuse = saturate((dot(n, L) + F.sunTint.w) / (1.0 + F.sunTint.w));
        float3 ambient = mix(F.ground.rgb, F.sky.rgb, n.y * 0.5 + 0.5) * ao;
        float3 light = ambient + F.sunTint.rgb * (F.sun.w * (diffuse - 0.3));
        // the palette's colour at the texel's own brightness (relative to the model's mean; foliage at 70% of its contrast, no
        // bright lime leaf tips), a tenth of the texel's own hue kept
        float4 target = mix(in.targetBark, in.target, foliage);
        float rel = mix(1.0, dot(albedo, float3(0.3, 0.59, 0.11)) / target.w, mix(1.0, 0.7, foliage));
        float3 tinted = mix(target.rgb * rel, albedo * (dot(target.rgb, float3(0.3, 0.59, 0.11)) / target.w), 0.1);
        // foliage a quarter brighter: measured against the game's cards in the same frames (track 1 f1600, track 3 f1500) the
        // models' crowns were 20% darker (their inner leaves are shaded, the cards are not)
        return tinted * mix(1.0, 1.25, foliage) * in.shade.rgb * light;
    }
    // how much a texel is foliage: its material's (or the impostor mask's) say, and in a one-texture model (`mixed`) only where
    // it is greener than red (trunks are brown and keep the bark colour)
    static float tree_model_foliage(float material, float mixed, float3 albedo) {
        return mixed > 0.5 ? material * smoothstep(-0.03, 0.03, albedo.g - albedo.r) : material;
    }
    static FOut tree_model_finish(RHLETreeModelOut in, float4 cmb, float3 n, constant RHLEDrawU &u) {
        VOut v;
        v.pos = in.pos; v.st = in.uv; v.stCenter = in.uv; v.shade = in.shade; v.wpos = in.wpos; v.wnrm = n;
        v.lookCur = in.lookCur; v.lookPrev = in.lookPrev;
        float4 shade = rhle_shade(v, u);
        if (u.lod.z == 0 && cmb.a < 0.5) discard_fragment();
        return rhle_finish(cmb, shade, v, u);
    }

    fragment FOut rhle_fs_tree_model(RHLETreeModelOut in [[stage_in]], constant RHLEDrawU &u [[buffer(0)]], constant RHLEForestU &F [[buffer(1)]],
                                     constant float4 &part [[buffer(5)]], texture2d<float> tex [[texture(0)]], sampler smp [[sampler(0)]],
                                     bool front [[front_facing]]) {
        tree_model_dissolve(in.pos, in.crownFade.y, F);
        float4 texel = tex.sample(smp, in.uv);
        // multisampled (alpha to coverage): a hard cut, every sample or none (a soft ramp leaves thin leaves part covered, and
        // TAA and the motion blur then thin them to a mist); TAA smooths the edges
        if (part.y > 0.5) texel.a = texel.a >= 0.5 ? 1.0 : 0.0;
        float3 n = normalize(in.wnrm);
        if (!front) n = -n;
        float3 col = tree_model_lit(in, texel.rgb, n, tree_model_foliage(part.x, part.z, texel.rgb), F);
        return tree_model_finish(in, float4(col, texel.a), n, u);
    }

    fragment FOut rhle_fs_tree_impostor(RHLETreeModelOut in [[stage_in]], constant RHLEDrawU &u [[buffer(0)]], constant RHLEForestU &F [[buffer(1)]],
                                        constant float4 &part [[buffer(5)]], texture2d<float> colour [[texture(0)]],
                                        texture2d<float> normals [[texture(1)]], sampler smp [[sampler(0)]]) {
        tree_model_dissolve(in.pos, in.crownFade.y, F);
        // between two views: a per-pixel dither by the angle (TAA blends it), no pop as the eye goes round
        float k = look_hash(uint2(in.pos.xy) + 3u, uint(F.xform.w) + 5u) < in.views.z ? in.views.y : in.views.x;
        float2 scale = float2(0.25, 0.5);
        float2 uv = (float2(fmod(k, 4.0), floor(k / 4.0)) + clamp(in.uv, 0.002, 0.998)) * scale;
        float2 dx = dfdx(in.uv) * scale, dy = dfdy(in.uv) * scale;   // the tile's own derivatives (no jump between tiles)
        float4 texel = colour.sample(smp, uv, gradient2d(dx, dy));
        float4 nm = normals.sample(smp, uv, gradient2d(dx, dy));
        float3 nl = nm.xyz * 2.0 - 1.0;
        float3 n = normalize(in.ax * nl.x + in.ay * nl.y + in.az * nl.z + 1e-5);
        float3 col = tree_model_lit(in, texel.rgb, n, tree_model_foliage(nm.a, part.y, texel.rgb), F);
        return tree_model_finish(in, float4(col, texel.a), n, u);
    }

    struct RHLETreeModelShadowOut { float4 pos [[position]]; float2 uv; };
    vertex RHLETreeModelShadowOut rhle_vs_tree_model_shadow(const device RHLEGlbIn *mesh [[buffer(0)]], constant RHLEViewU &view [[buffer(2)]],
                                                            const device RHLETreeModelInstance *trees [[buffer(4)]],
                                                            uint vid [[vertex_id]], uint iid [[instance_id]]) {
        RHLETreeModelShadowOut o;
        RHLETreeModelInstance t = trees[iid];
        o.pos = view.light * float4(tree_model_world(t, float3(mesh[vid].pos)), 1.0);
        o.uv = float2(mesh[vid].uv);
        if (t.axisX.w > 1.5) o.pos = float4(0.0, 0.0, -2.0, 1.0);   // the coarser level of a dissolve: the finer one casts
        return o;
    }
    fragment void rhle_fs_tree_model_shadow(RHLETreeModelShadowOut in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler smp [[sampler(0)]]) {
        if (tex.sample(smp, in.uv).a < 0.5) discard_fragment();
    }

    """
}

/// Where a frame's world positions are in the game's world: the game draws each view relative to its eye, 16 frame units to a game unit, x
/// negated unless the track is mirrored (render_view: the modelview's identity with x flipped, the eye's translation in every object's
/// matrix). Model trees are planted in the frame's positions; the track's paths and anything kept from frame to frame are the game's.
struct RHLEFrameSpace {
    static let scale: Float = 16
    let eye: SIMD3<Float>, xSign: Float
    /// The space of `view` of frame `f` (`eyes`: the views' eyes at the refresh's interpolation, else the frame's own); nil when the host
    /// did not give the frame's views.
    init?(_ f: RHLEFrame, view: Int, eyes: [SIMD3<Float>]? = nil) {
        let e = eyes ?? f.viewEyes
        guard e.indices.contains(view) else { return nil }
        eye = e[view]; xSign = f.mirrored ? 1 : -1
    }
    init(eye: SIMD3<Float>, xSign: Float) { self.eye = eye; self.xSign = xSign }
    func game(_ p: SIMD3<Float>) -> SIMD3<Float> { eye + SIMD3(p.x * xSign, p.y, p.z) / RHLEFrameSpace.scale }
    func frame(_ g: SIMD3<Float>) -> SIMD3<Float> { let d = (g - eye) * RHLEFrameSpace.scale; return SIMD3(d.x * xSign, d.y, d.z) }
}

/// The track's paths as one view of a frame sees them: points and distances in the frame's world units (x, z).
struct RHLETrackPathsInView {
    let paths: RHLETrackPaths
    let space: RHLEFrameSpace?
    /// No paths, or the frame's place in the world is not known: nothing to keep off.
    var isEmpty: Bool { space == nil || paths.isEmpty }
    func nearest(_ p: SIMD2<Float>, reach: Float) -> (point: SIMD2<Float>, distance: Float)? {
        guard let s = space else { return nil }
        let g = s.game(SIMD3(p.x, 0, p.y))
        guard let n = paths.nearest(SIMD2(g.x, g.z), reach: reach / RHLEFrameSpace.scale) else { return nil }
        let q = s.frame(SIMD3(n.point.x, s.eye.y, n.point.y))
        return (SIMD2(q.x, q.z), n.distance * RHLEFrameSpace.scale)
    }
}

/// The track's paths across the ground (x, z, game units): the minimap's route (a loop) and the AI's route lists (gcb_track_path), in a grid of
/// their segments: how far a point is from the nearest path, and that path's nearest point. The model trees keep off the road with it.
struct RHLETrackPaths {
    static let cell: Float = 1024
    private var segments: [(SIMD2<Float>, SIMD2<Float>)] = []
    private var grid: [SIMD2<Int32>: [Int32]] = [:]
    let signature: Int
    /// The paths as given (RUSH_TREE_OVERLAY's dump).
    let debugPaths: [[SIMD2<Float>]]

    /// `paths[0]` is the minimap's route, closed (its last point joins its first); the others are open. A venue without a minimap
    /// route (an arena) has no track: no paths.
    init(_ paths: [[SIMD2<Float>]]) {
        var h = Hasher()
        let paths = (paths.first?.count ?? 0) >= 2 ? paths : []
        debugPaths = paths
        for (k, p) in paths.enumerated() {
            for q in p { h.combine(q.x); h.combine(q.y) }
            guard p.count >= 2 else { continue }
            for i in 0..<(k == 0 ? p.count : p.count - 1) {
                let a = p[i], b = p[(i + 1) % p.count]
                if simd_distance(a, b) > 4 * RHLETrackPaths.cell { continue }   // a jump between pieces of a list, not road
                let s = Int32(segments.count)
                segments.append((a, b))
                let lo = simd_min(a, b), hi = simd_max(a, b)
                for x in Int32((lo.x / RHLETrackPaths.cell).rounded(.down))...Int32((hi.x / RHLETrackPaths.cell).rounded(.down)) {
                    for z in Int32((lo.y / RHLETrackPaths.cell).rounded(.down))...Int32((hi.y / RHLETrackPaths.cell).rounded(.down)) {
                        grid[SIMD2(x, z), default: []].append(s)
                    }
                }
            }
        }
        signature = h.finalize()
    }

    var isEmpty: Bool { segments.isEmpty }
    var segmentCount: Int { segments.count }

    /// The nearest path point within `reach` of `p` (x, z) and its distance; nil when none is that near.
    func nearest(_ p: SIMD2<Float>, reach: Float) -> (point: SIMD2<Float>, distance: Float)? {
        guard reach >= 0, !segments.isEmpty else { return nil }
        let lo = SIMD2<Int32>(Int32(((p.x - reach) / RHLETrackPaths.cell).rounded(.down)), Int32(((p.y - reach) / RHLETrackPaths.cell).rounded(.down)))
        let hi = SIMD2<Int32>(Int32(((p.x + reach) / RHLETrackPaths.cell).rounded(.down)), Int32(((p.y + reach) / RHLETrackPaths.cell).rounded(.down)))
        var best: (point: SIMD2<Float>, distance: Float)? = nil
        for x in lo.x...hi.x {
            for z in lo.y...hi.y {
                for s in grid[SIMD2(x, z)] ?? [] {
                    let (a, b) = segments[Int(s)]
                    let ab = b - a, l2 = simd_dot(ab, ab)
                    let t = l2 > 0 ? simd_clamp(simd_dot(p - a, ab) / l2, 0, 1) : 0
                    let q = a + ab * t, d = simd_distance(p, q)
                    if d <= reach && d < (best?.distance ?? .infinity) { best = (q, d) }
                }
            }
        }
        return best
    }
}
