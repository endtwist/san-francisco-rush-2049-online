// RenderHLE — per-object GLB model substitution.
//
// Rush 2049 draws named objects: every G_DL into a model-record level stream
// is one object call (RHLEObjCall: OBJS name + LOD, from the decompiled draw
// driver's tables). When the single resources folder holds
//   models/<OBJNAME>_LOD<n>.glb   or   models/<OBJNAME>.glb
// (or, with RUSH_PACK=<dir>, <dir>/models/... and <dir>/local/models/...; per car paint <OBJ>_LOD<n>@paint<k>.glb, k = the N64 paint
// colour index of the body's primary colour, RHLEObjCall.paintColor; or one repaintable <OBJ>@paint.glb, whose
// materials name a paint map and take the call's three paint colours when loaded, see "Repaintable models")
// the renderer skips the game's triangles for that call and draws the GLB
// instead, with the SAME MV / P / viewport the game set up for the call, so
// the game's transforms, culling, LOD choice and far-object scaling are kept.
//
// Materials: each primitive is drawn with the render state (combiner, render
// mode, depth, fog) of one of the call's own draws (material extras
// "rhle_draw": k = k-th draw of the call; default 0). TEXEL0/TEXEL1 = the
// material's baseColorTexture (or white), SHADE = COLOR_0 (or lit by the
// call's lights when the GLB has NORMALs and the draw used G_LIGHTING, or
// white), times baseColorFactor. Positions are in the object's own units
// (the N64 vertex units of the original model).
//
// Repaintable models (references/remaster-car-models.md). A material whose extras hold "rhle_paint": "<png uri>"
// has a paint map beside its base colour texture: its red, green and blue are the weights w1, w2, w3 of the
// primary, second and third paint colours C1..C3 of the call (TLUT entries 32, 64, 96: the colours
// car_paint_palette_build wrote). The texture drawn is  base.rgb + w1 C1 + w2 C2 + w3 C3  (clamped), base alpha.
// The model is built once per colour triple and kept; in the app on a background queue (buildsInBackground), the
// game's own geometry being drawn until it is ready.
//
// Game-textured models. A material whose extras hold "rhle_n64_tile": k keeps the game's textures: its primitive is drawn
// with the render state, tiles and textures of the call's first draw that samples tile k (RHLEDraw.texTile), exactly as
// that draw is, and its TEXCOORD_0 are N64 s, t in texels (after G_TEXTURE scale, before the tile shift), like the
// draw list's own vertices. A call with no draw on that tile this frame (every triangle of it culled) draws nothing of the
// primitive. tools/remaster/smooth_wheel.py writes the round wheel this way: whichever hubcap the game loads is drawn on it.
// "rhle_high_quality_only": true in the asset's extras: the renderer substitutes the model only with high quality on
// (RHLEConfig.highQuality), so a resources folder can hold it while the N64 look stays the game's own.
//
// Minimal glTF 2.0 binary reader: meshes/primitives (triangles), node
// hierarchy with matrix or TRS, float/normalized-integer accessors, u8/u16/u32
// indices, embedded (bufferView) or sibling-file PNG images, samplers.

import Foundation
import Metal
import simd

public struct RHLEModelVertex {        // 48 bytes of packed floats, matches RHLEGlbIn in RHLEShaders
    public var px, py, pz, nx, ny, nz, u, v, r, g, b, a: Float
    init(pos: SIMD3<Float>, normal: SIMD3<Float>, uv: SIMD2<Float>, rgba: SIMD4<Float>) {
        px = pos.x; py = pos.y; pz = pos.z; nx = normal.x; ny = normal.y; nz = normal.z
        u = uv.x; v = uv.y; r = rgba.x; g = rgba.y; b = rgba.z; a = rgba.w
    }
}

public final class RHLEModelPrimitive {
    public let vertices: MTLBuffer
    public let vertexCount: Int
    public let indices: MTLBuffer?
    public let indexCount: Int
    public let texture: MTLTexture?
    public let texW: Int, texH: Int
    public let wrapS: Int, wrapT: Int      // 0 repeat, 1 mirror, 2 clamp
    public let linear: Bool
    public let factor: SIMD4<Float>
    public let drawIndex: Int              // k-th draw of the call supplies the render state
    public let hasColor: Bool, hasNormal: Bool
    /// Game-textured: drawn as the call's draw that samples this tile (extras.rhle_n64_tile), TEXCOORD_0 in N64 texels; nil = own texture
    public let n64Tile: Int?
    public let material: String            // the glTF material's name ("" = none): reflections tell glass from paint by it
    init(vertices: MTLBuffer, vertexCount: Int, indices: MTLBuffer?, indexCount: Int, texture: MTLTexture?, texW: Int, texH: Int,
         wrapS: Int, wrapT: Int, linear: Bool, factor: SIMD4<Float>, drawIndex: Int, hasColor: Bool, hasNormal: Bool, n64Tile: Int? = nil,
         material: String = "") {
        self.material = material
        self.vertices = vertices; self.vertexCount = vertexCount; self.indices = indices; self.indexCount = indexCount
        self.texture = texture; self.texW = texW; self.texH = texH; self.wrapS = wrapS; self.wrapT = wrapT
        self.linear = linear; self.factor = factor; self.drawIndex = drawIndex; self.hasColor = hasColor; self.hasNormal = hasNormal
        self.n64Tile = n64Tile
    }
}

public final class RHLEModel {
    public let name: String
    public let primitives: [RHLEModelPrimitive]
    /// asset extras.rhle_high_quality_only: substituted only with high quality on
    public let highQualityOnly: Bool
    init(name: String, primitives: [RHLEModelPrimitive], highQualityOnly: Bool = false) {
        self.name = name; self.primitives = primitives; self.highQualityOnly = highQualityOnly
    }
}

public enum RHLEGLBError: Error { case notGLB, badJSON, badAccessor(String) }

public final class RHLEModelLibrary {
    let device: MTLDevice
    public private(set) var resources: URL?
    /// The optional pack (AppSettings.pack: RUSH_PACK or the Pack default): its models/ folder is searched before the resources folder's.
    public private(set) var pack: URL?
    var files: [String: URL] = [:]              // file name in a models/ folder -> its path (the pack's win)
    public private(set) var packCount = 0       // models the pack holds
    var cache: [String: RHLEModel?] = [:]
    var decodedImages: [URL: (w: Int, h: Int, rgba: [UInt8])] = [:]   // base and paint-map PNGs of repaintable models
    public private(set) var loadErrors: [String: String] = [:]
    /// Time spent reading and building models (GLB parse, repaint, upload) since the last `takeBuildTime()` (RUSH_PERF_LOG).
    public private(set) var buildSeconds: Double = 0
    public func takeBuildTime() -> Double { lock.lock(); defer { buildSeconds = 0; lock.unlock() }; return buildSeconds }
    /// Build models on a background queue (the app's renderer): a model not built yet is nil for the frames until it is
    /// ready, so the game's own geometry is drawn meanwhile and no frame waits for a GLB read or a repaint. Off (built
    /// in the call) for tools and tests.
    public var buildsInBackground = false
    let buildQueue = DispatchQueue(label: "RHLEModelLibrary.build", qos: .userInitiated)
    let lock = NSLock()                         // cache, pending, decodedImages, loadErrors, buildSeconds, generation
    var pending: Set<String> = []
    var generation = 0                          // reload() drops the builds started before it

    public init(device: MTLDevice, resources: URL?) {
        self.device = device
        setResources(resources)
    }

    public func setResources(_ url: URL?) {
        resources = url
        reload()
    }

    public func setPack(_ url: URL?) {
        pack = url
        reload()
    }

    func reload() {
        lock.lock()
        generation += 1
        pending = []
        cache = [:]
        decodedImages = [:]
        lock.unlock()
        files = [:]
        packCount = 0
        // later folders replace earlier names: the pack wins, and its local/ folder (models from outside the repository, not
        // committed with the pack, as local/textures in RHLETextureCache; tools/remaster/ui_blender: the menus' smooth UI models)
        let local = pack?.appendingPathComponent("local")
        for base in [resources, pack, local] {
            guard let dir = base?.appendingPathComponent("models"),
                  let names = try? FileManager.default.contentsOfDirectory(atPath: dir.path) else { continue }
            let glbs = names.filter { $0.lowercased().hasSuffix(".glb") }
            for n in glbs { files[n] = dir.appendingPathComponent(n) }
            if base != resources { packCount += glbs.count }
        }
    }

    public var isEmpty: Bool { files.isEmpty }

    /// The substitute for (object name, LOD, paint), or nil. `paint` is the N64 paint colour index (0..31) of a car body's
    /// primary colour, `trim` its second and third colours (stripes, trim), or nil. Files, first that exists:
    /// <OBJ>[_LOD<n>]@paint<k>-<second>-<third>.glb (a car whose stripes show), <OBJ>[_LOD<n>]@paint<k>.glb, <OBJ>_LOD<n>.glb, <OBJ>.glb.
    /// An object that has paint variants but none for this paint keeps the game's own geometry, unless an unpainted file exists.
    /// `colors` are the call's three paint colours (RGBA5551, TLUT entries 32, 64, 96); with them a repaintable
    /// <OBJ>[_LOD<n>]@paint.glb is tried after the per-paint files and built for those colours.
    public func model(name: String, lod: Int, paint: Int? = nil, trim: (second: Int, third: Int)? = nil,
                      colors: (UInt16, UInt16, UInt16)? = nil) -> RHLEModel? {
        if files.isEmpty || name.isEmpty { return nil }
        let lodName = "\(name)_LOD\(lod)"
        var candidates: [String] = []
        if let k = paint {
            if let t = trim { candidates += ["\(lodName)@paint\(k)-\(t.second)-\(t.third)", "\(name)@paint\(k)-\(t.second)-\(t.third)"] }
            candidates += ["\(lodName)@paint\(k)", "\(name)@paint\(k)"]
        }
        if colors != nil { candidates += ["\(lodName)@paint", "\(name)@paint"] }
        candidates += [lodName, name]
        guard let file = candidates.first(where: { files[$0 + ".glb"] != nil }) else { return nil }
        let repaint = file.hasSuffix("@paint") ? colors : nil
        let key = repaint.map { "\(file)#\($0.0)-\($0.1)-\($0.2)" } ?? file
        lock.lock()
        if let m = cache[key] { lock.unlock(); return m }
        if pending.contains(key) { lock.unlock(); return nil }
        pending.insert(key)
        let started = generation
        lock.unlock()
        let url = files[file + ".glb"]!
        let colors = repaint.map { [$0.0, $0.1, $0.2].map(RHLEModelLibrary.rgb5551) }
        let build = { [self] in
            let t0 = CFAbsoluteTimeGetCurrent()
            var m: RHLEModel?
            var failure: String?
            do {
                m = try RHLEModelLibrary.loadGLB(url: url, device: device, name: name, paint: colors, decoded: { url in
                    self.lock.lock(); let known = self.decodedImages[url]; self.lock.unlock()
                    if let d = known { return d }
                    let d = RHLEImage.loadPNG(url)
                    if let d = d { self.lock.lock(); self.decodedImages[url] = d; self.lock.unlock() }
                    return d
                })
            } catch { failure = "\(error)" }
            lock.lock()
            if generation == started {
                cache[key] = m
                if let f = failure { loadErrors[key] = f }
                pending.remove(key)
                buildSeconds += CFAbsoluteTimeGetCurrent() - t0
            }
            lock.unlock()
        }
        if buildsInBackground {
            buildQueue.async(execute: build)
            return nil
        }
        build()
        lock.lock(); defer { lock.unlock() }
        return cache[key] ?? nil
    }

    /// An RGBA5551 colour as 0..1 RGB (each 5-bit field / 31, as the renderer reads TLUT colours).
    static func rgb5551(_ c: UInt16) -> SIMD3<Float> {
        SIMD3(Float((c >> 11) & 31) / 31, Float((c >> 6) & 31) / 31, Float((c >> 1) & 31) / 31)
    }

    /// The texture of a repaintable material: base.rgb + paint.r * C1 + paint.g * C2 + paint.b * C3, clamped; base alpha.
    static func paintedPixels(base: (w: Int, h: Int, rgba: [UInt8]), paintMap: (w: Int, h: Int, rgba: [UInt8]),
                              colors: [SIMD3<Float>]) -> [UInt8]? {
        guard base.w == paintMap.w, base.h == paintMap.h, colors.count == 3 else { return nil }
        var out = base.rgba
        let c1 = colors[0], c2 = colors[1], c3 = colors[2]
        base.rgba.withUnsafeBufferPointer { b in
            paintMap.rgba.withUnsafeBufferPointer { p in
                out.withUnsafeMutableBufferPointer { o in
                    for i in 0..<(base.w * base.h) {
                        let w1 = Float(p[4 * i]) / 255, w2 = Float(p[4 * i + 1]) / 255, w3 = Float(p[4 * i + 2]) / 255
                        if w1 == 0 && w2 == 0 && w3 == 0 { continue }
                        let rgb = SIMD3(Float(b[4 * i]), Float(b[4 * i + 1]), Float(b[4 * i + 2])) + 255 * (w1 * c1 + w2 * c2 + w3 * c3)
                        let v = simd_clamp(rgb, SIMD3(repeating: 0), SIMD3(repeating: 255)) + 0.5
                        o[4 * i] = UInt8(v.x); o[4 * i + 1] = UInt8(v.y); o[4 * i + 2] = UInt8(v.z)
                    }
                }
            }
        }
        return out
    }

    /// DEV-ONLY (RUSH_XTRACK prototype): one primitive per distinct material state, so a
    /// whole-course model costs one draw per texture instead of one per glTF primitive.
    public static func merged(_ m: RHLEModel, device: MTLDevice) -> RHLEModel {
        var groups: [String: [RHLEModelPrimitive]] = [:]
        var order: [String] = []
        for p in m.primitives {
            let t = p.texture.map { String(UInt(bitPattern: ObjectIdentifier($0).hashValue)) } ?? "-"
            let key = "\(t)|\(p.wrapS)|\(p.wrapT)|\(p.linear)|\(p.factor)|\(p.drawIndex)|\(p.hasColor)|\(p.hasNormal)|\(p.n64Tile ?? -1)"
            if groups[key] == nil { order.append(key) }
            groups[key, default: []].append(p)
        }
        var out: [RHLEModelPrimitive] = []
        for k in order {
            let ps = groups[k]!
            var verts = [RHLEModelVertex](); var idx = [UInt32]()
            for p in ps {
                let base = UInt32(verts.count)
                let vp = p.vertices.contents().bindMemory(to: RHLEModelVertex.self, capacity: p.vertexCount)
                verts.append(contentsOf: UnsafeBufferPointer(start: vp, count: p.vertexCount))
                if let ib = p.indices {
                    let ip = ib.contents().bindMemory(to: UInt32.self, capacity: p.indexCount)
                    for i in 0..<p.indexCount { idx.append(base + ip[i]) }
                } else { for i in 0..<UInt32(p.vertexCount) { idx.append(base + i) } }
            }
            guard let vb = verts.withUnsafeBytes({ device.makeBuffer(bytes: $0.baseAddress!, length: max(48, $0.count)) }),
                  let ib = idx.withUnsafeBytes({ device.makeBuffer(bytes: $0.baseAddress!, length: max(4, $0.count)) }) else { continue }
            let p = ps[0]
            out.append(RHLEModelPrimitive(vertices: vb, vertexCount: verts.count, indices: ib, indexCount: idx.count, texture: p.texture,
                                          texW: p.texW, texH: p.texH, wrapS: p.wrapS, wrapT: p.wrapT, linear: p.linear, factor: p.factor,
                                          drawIndex: p.drawIndex, hasColor: p.hasColor, hasNormal: p.hasNormal, n64Tile: p.n64Tile,
                                          material: p.material))
        }
        return RHLEModel(name: m.name, primitives: out, highQualityOnly: m.highQualityOnly)
    }

    // MARK: glTF binary

    /// `paint`: the three paint colours for a repaintable model (nil = draw the base colour textures as they are);
    /// `decoded` reads (and may cache) the PNGs of repaintable materials.
    public static func loadGLB(url: URL, device: MTLDevice, name: String, paint: [SIMD3<Float>]? = nil,
                               decoded: ((URL) -> (w: Int, h: Int, rgba: [UInt8])?)? = nil) throws -> RHLEModel {
        let data = try Data(contentsOf: url)
        func u32(_ o: Int) -> UInt32 { data.withUnsafeBytes { $0.loadUnaligned(fromByteOffset: o, as: UInt32.self) } }
        guard data.count >= 20, u32(0) == 0x46546C67, u32(4) == 2 else { throw RHLEGLBError.notGLB }
        var off = 12
        var json: [String: Any] = [:]
        var bin = Data()
        while off + 8 <= data.count {
            let len = Int(u32(off)), type = u32(off + 4)
            let body = data.subdata(in: (off + 8)..<min(data.count, off + 8 + len))
            if type == 0x4E4F534A { json = (try JSONSerialization.jsonObject(with: body) as? [String: Any]) ?? [:] }
            else if type == 0x004E4942 { bin = body }
            off += 8 + len
        }
        guard !json.isEmpty else { throw RHLEGLBError.badJSON }
        let accessors = json["accessors"] as? [[String: Any]] ?? []
        let views = json["bufferViews"] as? [[String: Any]] ?? []
        let meshes = json["meshes"] as? [[String: Any]] ?? []
        let materials = json["materials"] as? [[String: Any]] ?? []
        let textures = json["textures"] as? [[String: Any]] ?? []
        let images = json["images"] as? [[String: Any]] ?? []
        let samplers = json["samplers"] as? [[String: Any]] ?? []
        let nodes = json["nodes"] as? [[String: Any]] ?? []

        func int(_ d: [String: Any], _ k: String, _ def: Int = 0) -> Int { (d[k] as? NSNumber)?.intValue ?? def }
        func viewBytes(_ vi: Int) -> (Data, Int) {
            let v = views[vi]
            let o = int(v, "byteOffset"), l = int(v, "byteLength")
            return (bin.subdata(in: o..<min(bin.count, o + l)), int(v, "byteStride"))
        }
        func readFloats(_ ai: Int) throws -> (n: Int, comps: Int, v: [Float]) {
            guard ai >= 0, ai < accessors.count else { throw RHLEGLBError.badAccessor("index \(ai)") }
            let a = accessors[ai]
            let comps = ["SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4][a["type"] as? String ?? ""] ?? 0
            let ct = int(a, "componentType"), cnt = int(a, "count"), norm = (a["normalized"] as? Bool) ?? false
            guard comps > 0, let bvi = a["bufferView"] as? NSNumber else { throw RHLEGLBError.badAccessor("type") }
            let (bytes, stride0) = viewBytes(bvi.intValue)
            let csz = [5126: 4, 5125: 4, 5123: 2, 5122: 2, 5121: 1, 5120: 1][ct] ?? 4
            let stride = stride0 > 0 ? stride0 : csz * comps
            let base = int(a, "byteOffset")
            var out = [Float](repeating: 0, count: cnt * comps)
            try bytes.withUnsafeBytes { p in
                for i in 0..<cnt {
                    for c in 0..<comps {
                        let o = base + i * stride + c * csz
                        guard o + csz <= p.count else { throw RHLEGLBError.badAccessor("range") }
                        var f: Float
                        switch ct {
                        case 5126: f = p.loadUnaligned(fromByteOffset: o, as: Float.self)
                        case 5125: f = Float(p.loadUnaligned(fromByteOffset: o, as: UInt32.self))
                        case 5123: let v = p.loadUnaligned(fromByteOffset: o, as: UInt16.self); f = norm ? Float(v) / 65535 : Float(v)
                        case 5122: let v = p.loadUnaligned(fromByteOffset: o, as: Int16.self); f = norm ? max(Float(v) / 32767, -1) : Float(v)
                        case 5121: let v = p.load(fromByteOffset: o, as: UInt8.self); f = norm ? Float(v) / 255 : Float(v)
                        default: let v = p.load(fromByteOffset: o, as: Int8.self); f = norm ? max(Float(v) / 127, -1) : Float(v)
                        }
                        out[i * comps + c] = f
                    }
                }
            }
            return (cnt, comps, out)
        }
        // images -> textures (cached per image)
        var imageTex: [Int: (MTLTexture, Int, Int)] = [:]
        func image(_ ii: Int) -> (MTLTexture, Int, Int)? {
            if let t = imageTex[ii] { return t }
            guard ii >= 0, ii < images.count else { return nil }
            let im = images[ii]
            var px: (w: Int, h: Int, rgba: [UInt8])?
            if let bv = im["bufferView"] as? NSNumber { px = RHLEImage.loadPNG(data: viewBytes(bv.intValue).0) }
            else if let uri = im["uri"] as? String, !uri.hasPrefix("data:") {
                px = RHLEImage.loadPNG(url.deletingLastPathComponent().appendingPathComponent(uri))
            }
            guard let p = px, let t = makeTexture(p.w, p.h, p.rgba) else { return nil }
            imageTex[ii] = (t, p.w, p.h)
            return imageTex[ii]
        }
        func makeTexture(_ w: Int, _ h: Int, _ rgba: [UInt8]) -> MTLTexture? {
            let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: w, height: h, mipmapped: false)
            d.usage = .shaderRead
            guard let t = device.makeTexture(descriptor: d) else { return nil }
            rgba.withUnsafeBytes { t.replace(region: MTLRegionMake2D(0, 0, w, h), mipmapLevel: 0, withBytes: $0.baseAddress!, bytesPerRow: w * 4) }
            return t
        }
        // a repaintable material's texture for `paint` (one per material and image)
        var paintedTex: [String: (MTLTexture, Int, Int)] = [:]
        func painted(_ ii: Int, paintMapURI: String, colors: [SIMD3<Float>]) -> (MTLTexture, Int, Int)? {
            let key = "\(ii)|\(paintMapURI)"
            if let t = paintedTex[key] { return t }
            guard ii >= 0, ii < images.count, let uri = images[ii]["uri"] as? String, let read = decoded else { return nil }
            let dir = url.deletingLastPathComponent()
            guard let base = read(dir.appendingPathComponent(uri)), let map = read(dir.appendingPathComponent(paintMapURI)),
                  let px = paintedPixels(base: base, paintMap: map, colors: colors), let t = makeTexture(base.w, base.h, px) else { return nil }
            paintedTex[key] = (t, base.w, base.h)
            return paintedTex[key]
        }
        // node transforms
        func nodeMatrix(_ n: [String: Any]) -> simd_float4x4 {
            if let m = n["matrix"] as? [NSNumber], m.count == 16 {
                let f = m.map { $0.floatValue }
                return simd_float4x4(SIMD4(f[0], f[1], f[2], f[3]), SIMD4(f[4], f[5], f[6], f[7]),
                                     SIMD4(f[8], f[9], f[10], f[11]), SIMD4(f[12], f[13], f[14], f[15]))
            }
            var m = matrix_identity_float4x4
            if let s = n["scale"] as? [NSNumber], s.count == 3 { m = simd_float4x4(diagonal: SIMD4(s[0].floatValue, s[1].floatValue, s[2].floatValue, 1)) }
            if let r = n["rotation"] as? [NSNumber], r.count == 4 {
                let q = simd_quatf(ix: r[0].floatValue, iy: r[1].floatValue, iz: r[2].floatValue, r: r[3].floatValue)
                m = simd_float4x4(q) * m
            }
            if let t = n["translation"] as? [NSNumber], t.count == 3 {
                var tm = matrix_identity_float4x4
                tm.columns.3 = SIMD4(t[0].floatValue, t[1].floatValue, t[2].floatValue, 1)
                m = tm * m
            }
            return m
        }
        var instances: [(Int, simd_float4x4)] = []
        func walk(_ ni: Int, _ parent: simd_float4x4, _ depth: Int) {
            guard ni >= 0, ni < nodes.count, depth < 32 else { return }
            let n = nodes[ni]
            let m = parent * nodeMatrix(n)
            if let mi = n["mesh"] as? NSNumber { instances.append((mi.intValue, m)) }
            for c in (n["children"] as? [NSNumber] ?? []) { walk(c.intValue, m, depth + 1) }
        }
        let scenes = json["scenes"] as? [[String: Any]] ?? []
        let sceneIdx = int(json, "scene")
        if sceneIdx < scenes.count, let roots = scenes[sceneIdx]["nodes"] as? [NSNumber] {
            for r in roots { walk(r.intValue, matrix_identity_float4x4, 0) }
        } else if nodes.isEmpty {
            for mi in 0..<meshes.count { instances.append((mi, matrix_identity_float4x4)) }
        }

        var prims: [RHLEModelPrimitive] = []
        for (mi, xf) in instances where mi < meshes.count {
            let nxf = simd_float3x3(SIMD3(xf.columns.0.x, xf.columns.0.y, xf.columns.0.z),
                                    SIMD3(xf.columns.1.x, xf.columns.1.y, xf.columns.1.z),
                                    SIMD3(xf.columns.2.x, xf.columns.2.y, xf.columns.2.z)).inverse.transpose
            for pr in (meshes[mi]["primitives"] as? [[String: Any]] ?? []) {
                if int(pr, "mode", 4) != 4 { continue }      // triangles only
                guard let attrs = pr["attributes"] as? [String: Any], let pa = attrs["POSITION"] as? NSNumber else { continue }
                let pos = try readFloats(pa.intValue)
                let nrm = try (attrs["NORMAL"] as? NSNumber).map { try readFloats($0.intValue) }
                let uv = try (attrs["TEXCOORD_0"] as? NSNumber).map { try readFloats($0.intValue) }
                let col = try (attrs["COLOR_0"] as? NSNumber).map { try readFloats($0.intValue) }
                var verts = [RHLEModelVertex]()
                verts.reserveCapacity(pos.n)
                for i in 0..<pos.n {
                    let p4 = xf * SIMD4(pos.v[3 * i], pos.v[3 * i + 1], pos.v[3 * i + 2], 1)
                    var n3 = SIMD3<Float>(0, 0, 1)
                    if let nn = nrm { n3 = simd_normalize(nxf * SIMD3(nn.v[3 * i], nn.v[3 * i + 1], nn.v[3 * i + 2])) }
                    let t2 = uv.map { SIMD2($0.v[2 * i], $0.v[2 * i + 1]) } ?? .zero
                    var c4 = SIMD4<Float>(1, 1, 1, 1)
                    if let cc = col { c4 = cc.comps == 4 ? SIMD4(cc.v[4 * i], cc.v[4 * i + 1], cc.v[4 * i + 2], cc.v[4 * i + 3])
                                                         : SIMD4(cc.v[3 * i], cc.v[3 * i + 1], cc.v[3 * i + 2], 1) }
                    verts.append(RHLEModelVertex(pos: SIMD3(p4.x, p4.y, p4.z), normal: n3, uv: t2, rgba: c4))
                }
                var ib: MTLBuffer?
                var icount = 0
                if let ia = pr["indices"] as? NSNumber {
                    let idx = try readFloats(ia.intValue).v.map { UInt32($0) }
                    icount = idx.count
                    ib = idx.withUnsafeBytes { device.makeBuffer(bytes: $0.baseAddress!, length: max(4, $0.count)) }
                }
                guard let vb = verts.withUnsafeBytes({ device.makeBuffer(bytes: $0.baseAddress!, length: max(48, $0.count)) }) else { continue }
                var tex: (MTLTexture, Int, Int)?
                var factor = SIMD4<Float>(1, 1, 1, 1)
                var drawIndex = 0
                var n64Tile: Int?
                var wrapS = 0, wrapT = 0, linear = true
                var materialName = ""
                if let matI = pr["material"] as? NSNumber, matI.intValue < materials.count {
                    let mat = materials[matI.intValue]
                    materialName = mat["name"] as? String ?? ""
                    if let ex = mat["extras"] as? [String: Any], let k = ex["rhle_draw"] as? NSNumber { drawIndex = k.intValue }
                    if let ex = mat["extras"] as? [String: Any], let k = ex["rhle_n64_tile"] as? NSNumber { n64Tile = k.intValue }
                    let pbr = mat["pbrMetallicRoughness"] as? [String: Any] ?? [:]
                    if let f = pbr["baseColorFactor"] as? [NSNumber], f.count == 4 { factor = SIMD4(f.map { $0.floatValue }) }
                    if let bct = pbr["baseColorTexture"] as? [String: Any], let ti = bct["index"] as? NSNumber, ti.intValue < textures.count {
                        let tx = textures[ti.intValue]
                        if let src = tx["source"] as? NSNumber {
                            if let colors = paint, let ex = mat["extras"] as? [String: Any], let map = ex["rhle_paint"] as? String {
                                tex = painted(src.intValue, paintMapURI: map, colors: colors) ?? image(src.intValue)
                            } else { tex = image(src.intValue) }
                        }
                        if let si = tx["sampler"] as? NSNumber, si.intValue < samplers.count {
                            let s = samplers[si.intValue]
                            func wm(_ v: Int) -> Int { v == 33648 ? 1 : (v == 33071 ? 2 : 0) }
                            wrapS = wm(int(s, "wrapS", 10497)); wrapT = wm(int(s, "wrapT", 10497))
                            linear = int(s, "magFilter", 9729) != 9728
                        }
                    }
                }
                prims.append(RHLEModelPrimitive(vertices: vb, vertexCount: verts.count, indices: ib, indexCount: icount,
                                                texture: tex?.0, texW: tex?.1 ?? 1, texH: tex?.2 ?? 1, wrapS: wrapS, wrapT: wrapT,
                                                linear: linear, factor: factor, drawIndex: drawIndex,
                                                hasColor: col != nil, hasNormal: nrm != nil, n64Tile: n64Tile, material: materialName))
            }
        }
        let assetExtras = (json["asset"] as? [String: Any])?["extras"] as? [String: Any]
        return RHLEModel(name: name, primitives: prims, highQualityOnly: (assetExtras?["rhle_high_quality_only"] as? Bool) ?? false)
    }
}
