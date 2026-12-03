// RenderHLE — texture cache keyed by the references/display-lists-and-textures.md texture key.
//
// One Metal texture per KEY, persistent across frames, LRU-evicted by the
// frame it was last used in. A key is resolved in this order:
//   1. <pack>/local/textures/<KEY>.png (and its aliases.json), then <pack>/textures/<KEY>.png, then
//      <pack>/textures/aliases.json, when a texture pack is set (setTexturePack; off unless the user picks one:
//      RUSH_PACK / the Pack user default, AppSettings.pack). local/ holds the pack's art from outside the
//      repository, not committed with the pack (tools/remaster/title_hd.py: the title picture at 8x)
//   2. <resources>/textures/<KEY>.png          (any resolution: hi-res packs)
//   3. <resources>/textures/aliases.json       {"KEY": "OTHERKEY" | "file.png"}
//      (many keys -> one asset: animated / per-frame textures, references/display-lists-and-textures.md)
//   4. the texels the interpreter decoded from TMEM for this frame
// A folder's textures/glyph_boxes.json lists the glyph cells of its font pages (RHLEGlyphCells.swift).
// The pack is an overlay folder with the same textures/ layout
// (tools/remaster/build_pack.sh writes one); everything else comes
// from the one resources folder.
//
// A replacement is sampled in the ORIGINAL texel space: the shader divides by
// the decoded (w, h) of the key, so ST, tile shift/mask/mirror/clamp stay the
// game's and a 4x pack needs no UV changes. Replacements larger than the
// original get a Metal mip chain (trilinear) so minification does not alias;
// the N64 mip chain (G_TL_LOD) itself is still the game's tiles.
//
// High quality (highQuality, RHLEConfig.highQuality): every texture gets a mip chain built on the CPU (RHLEMipChain: alpha-
// weighted box, cut-out coverage kept), the replacements' on the background decode. A replacement file is uploaded once and
// shared by every key that resolves to it (a pack points all the N64 mip-level keys of a texture at one image): the entry
// carries the file's path. Every N64 level's key samples the same place of the shared image (RHLERenderer), and its chain
// picks the level from the derivatives in the replacement's own texel space.

import Foundation
import Metal

public struct RHLETextureCacheStats {
    public var hits = 0, misses = 0, substituted = 0, evicted = 0, resident = 0
    /// Replacement images loaded and uploaded: their bytes (level 0, RGBA8) and the time spent
    /// reading the PNG, uploading and building the mip chain.
    public var substitutedBytes = 0
    public var substituteMs = 0.0
}

/// A value behind a lock (the pack's background decode and the render thread share it).
final class RHLELocked<T> {
    private var value: T
    private let lock = NSLock()
    init(_ v: T) { value = v }
    func withLock<R>(_ body: (inout T) -> R) -> R { lock.lock(); defer { lock.unlock() }; return body(&value) }
}

/// One folder searched for replacements: textures/<KEY>.png and textures/aliases.json.
struct RHLETextureFolder {
    let textures: URL
    var available: Set<UInt64> = []       // keys with a textures/<KEY>.png
    var aliases: [UInt64: String] = [:]   // key -> file name in textures/
    var glyphPages: [UInt64: RHLEGlyphPage] = [:]   // key -> its glyph cells (textures/glyph_boxes.json, RHLEGlyphCells.swift)

    init(root: URL) {
        textures = root.appendingPathComponent("textures")
        if let names = try? FileManager.default.contentsOfDirectory(atPath: textures.path) {
            for n in names where n.hasSuffix(".png") && n.count == 20 {
                if let k = UInt64(n.prefix(16), radix: 16) { available.insert(k) }
            }
        }
        if let d = try? Data(contentsOf: textures.appendingPathComponent("aliases.json")),
           let obj = try? JSONSerialization.jsonObject(with: d) as? [String: String] {
            for (k, v) in obj {
                guard let key = UInt64(k, radix: 16) else { continue }
                aliases[key] = v.hasSuffix(".png") ? v : v.uppercased() + ".png"
            }
        }
        glyphPages = RHLEGlyphPage.load(textures.appendingPathComponent("glyph_boxes.json"))
    }

    /// The file replacing `key` in this folder, directly or by alias.
    func file(for key: UInt64) -> URL? {
        if available.contains(key) { return textures.appendingPathComponent(String(format: "%016llX.png", key)) }
        if let a = aliases[key] { return textures.appendingPathComponent(a) }
        return nil
    }
}

public final class RHLETextureCache {
    public struct Entry {
        public let texture: MTLTexture
        public let substituted: Bool
        public let mipmapped: Bool
        var lastFrame: UInt64
        /// High quality: the replacement file this key shares its texture with (nil: an image of its own).
        public var sharedFile: String? = nil
        /// The replacement is larger than the N64 texture (a high-resolution pack), not the game's own texels at their own size
        /// (the resources folder holds every extracted texture as a same-size PNG).
        public var upscaled = false
    }

    let device: MTLDevice
    let queue: MTLCommandQueue?
    public private(set) var resources: URL?
    public private(set) var texturePack: URL?
    var packFolder: RHLETextureFolder?
    var localFolder: RHLETextureFolder?   // <pack>/local, searched before the pack (nil: none, or nothing in it)
    var resourceFolder: RHLETextureFolder?
    var entries: [UInt64: Entry] = [:]
    /// High quality: one texture (with its mip chain) per replacement file, shared by the keys that resolve to it.
    var fileTextures: [String: MTLTexture] = [:]
    /// High quality: CPU mip chains for every texture, replacements shared per file (see the header). Changing it drops the cache.
    public var highQuality = false {
        didSet {
            guard highQuality != oldValue else { return }
            entries.removeAll()
            fileTextures.removeAll()
            dropSkyPanels()
            decodeInBackground()
        }
    }
    public var maxResident = 4096          // textures kept (LRU beyond this)
    /// Keys not seen for this many frames are dropped at endFrame() (animated water/ticker frames are distinct keys,
    /// references/display-lists-and-textures.md; maxResident bounds them too). Ten minutes: at 10 s a lap's track sections were
    /// dropped before the car came round again, and each return made 80-200 textures in one refresh (12-40 ms of encode on track 1).
    public var maxIdleFrames: UInt64 = 36000
    public private(set) var frame: UInt64 = 0
    public var stats = RHLETextureCacheStats()

    public init(device: MTLDevice, resources: URL?) {
        self.device = device
        queue = device.makeCommandQueue()
        setResources(resources)
    }

    /// (Re)index the resources folder. Called once at start-up and whenever
    /// the folder changes; never per frame.
    public func setResources(_ url: URL?) {
        resources = url
        resourceFolder = url.map { RHLETextureFolder(root: $0) }
        entries.removeAll()
        fileTextures.removeAll()
        dropSkyPanels()
        decodeInBackground()
    }

    /// Set (or clear, nil) the texture pack searched before the resources folder.
    public func setTexturePack(_ url: URL?) {
        texturePack = url
        packFolder = url.map { RHLETextureFolder(root: $0) }
        localFolder = url.map { RHLETextureFolder(root: $0.appendingPathComponent("local")) }
            .flatMap { $0.available.isEmpty && $0.aliases.isEmpty ? nil : $0 }
        entries.removeAll()
        fileTextures.removeAll()
        dropSkyPanels()
        decodeInBackground()
    }

    /// The replacement images of the pack and the resources folder are decoded on a background queue as soon as the folders are
    /// set, the pack's first, so a key's first use only uploads (decoding a pack's PNGs as the race started drew the first race
    /// frames up to 290 ms late; the resources folder's, 10-17 ms refreshes as new track sections came into view).
    private func decodeInBackground() {
        decoded.withLock { $0 = [:] }
        let generation = decodeGeneration.withLock { g -> Int in g += 1; return g }
        let files = [localFolder, packFolder, resourceFolder].compactMap { $0 }.flatMap { folder in
            Set(folder.available.map { folder.file(for: $0)! } + folder.aliases.keys.compactMap { folder.file(for: $0) })
                .sorted { $0.path < $1.path }
        }
        guard !files.isEmpty else { return }
        let chains = highQuality
        DispatchQueue.global(qos: .utility).async { [weak self] in
            for f in files {
                guard let self = self, self.decodeGeneration.withLock({ $0 }) == generation else { return }
                if self.decoded.withLock({ $0[f.path] != nil }) { continue }
                if let img = RHLEImage.loadPNG(f) {
                    let levels = chains ? RHLEMipChain.build(w: img.w, h: img.h, rgba: img.rgba) : []
                    self.decoded.withLock { $0[f.path] = (img.w, img.h, img.rgba, levels) }
                }
            }
        }
    }

    /// The replacement images decoded so far (file path -> RGBA; with highQuality, its CPU mip chain), filled by decodeInBackground.
    let decoded = RHLELocked<[String: (w: Int, h: Int, rgba: [UInt8], levels: [RHLEMipChain.Level])]>([:])
    let decodeGeneration = RHLELocked<Int>(0)

    /// Keys the texture pack replaces (its PNGs and its aliases).
    public var texturePackCount: Int { (packFolder?.available.count ?? 0) + (packFolder?.aliases.count ?? 0) }

    public func beginFrame() { frame += 1 }

    /// Textures made this refresh whose mipmaps are still to be generated: one command buffer at endFrame for all of them (one
    /// command buffer per texture cost about 0.3 ms each, 14 ms in a refresh that met 46 new replacements).
    private var pendingMipmaps: [MTLTexture] = []

    private func generatePendingMipmaps() {
        guard !pendingMipmaps.isEmpty else { return }
        if let cb = queue?.makeCommandBuffer(), let bl = cb.makeBlitCommandEncoder() {
            for t in pendingMipmaps { bl.generateMipmaps(for: t) }
            bl.endEncoding()
            cb.commit()
        }
        pendingMipmaps.removeAll(keepingCapacity: true)
    }

    public func endFrame() {
        generatePendingMipmaps()
        if frame % 60 == 0 { skyPanels = skyPanels.filter { frame - $0.value.lastFrame < 600 } }   // ten seconds unused
        if entries.count > maxResident || frame % 60 == 0 {
            let cutoff = frame > maxIdleFrames ? frame - maxIdleFrames : 0
            var drop = entries.filter { $0.value.lastFrame < cutoff }.map { $0.key }
            if entries.count - drop.count > maxResident {
                let rest = entries.filter { $0.value.lastFrame >= cutoff }.sorted { $0.value.lastFrame < $1.value.lastFrame }
                drop += rest.prefix(entries.count - drop.count - maxResident).map { $0.key }
            }
            for k in drop { entries.removeValue(forKey: k) }
            stats.evicted += drop.count
            if !drop.isEmpty && !fileTextures.isEmpty {
                let used = Set(entries.values.compactMap { $0.sharedFile })
                fileTextures = fileTextures.filter { used.contains($0.key) }
            }
        }
        stats.resident = entries.count
    }

    /// Whether the resources folder replaces `key` (directly or by alias).
    public func hasReplacement(_ key: UInt64) -> Bool { replacementFile(key) != nil }

    /// The glyph cells of `key`'s replacement, from the folder its image comes from (nil: none, or no replacement).
    public func glyphPage(_ key: UInt64) -> RHLEGlyphPage? {
        if let local = localFolder, local.file(for: key) != nil { return local.glyphPages[key] }
        if let pack = packFolder, pack.file(for: key) != nil { return pack.glyphPages[key] }
        if let res = resourceFolder, res.file(for: key) != nil { return res.glyphPages[key] }
        return nil
    }

    /// The pack's file for `key` (its local/ folder's first), else the resources folder's.
    func replacementFile(_ key: UInt64) -> URL? {
        localFolder?.file(for: key) ?? packFolder?.file(for: key) ?? resourceFolder?.file(for: key)
    }

    /// The Metal texture for texture-table entry `i` of `frame`.
    public func texture(_ i: Int, of frame: RHLEFrame) -> Entry? {
        guard i >= 0, i < frame.textures.count else { return nil }
        let info = frame.textures[i]
        if var e = entries[info.key] {
            e.lastFrame = self.frame
            entries[info.key] = e
            stats.hits += 1
            return e
        }
        stats.misses += 1
        var made: Entry?
        if highQuality, let f = replacementFile(info.key) {
            let t0 = CFAbsoluteTimeGetCurrent()
            if let t = sharedTexture(f) {
                made = Entry(texture: t, substituted: true, mipmapped: true, lastFrame: self.frame, sharedFile: f.path,
                             upscaled: t.width > info.w || t.height > info.h)
            }
            stats.substituteMs += (CFAbsoluteTimeGetCurrent() - t0) * 1000
        } else if let f = replacementFile(info.key) {
            let t0 = CFAbsoluteTimeGetCurrent()
            if let img = decoded.withLock({ $0[f.path] }).map({ (w: $0.w, h: $0.h, rgba: $0.rgba) }) ?? RHLEImage.loadPNG(f) {
                let big = img.w > info.w || img.h > info.h
                if let t = upload(w: img.w, h: img.h, bytes: img.rgba, mipmapped: big) {
                    made = Entry(texture: t, substituted: true, mipmapped: big, lastFrame: self.frame)
                    stats.substituted += 1
                    stats.substitutedBytes += img.w * img.h * 4
                }
            }
            stats.substituteMs += (CFAbsoluteTimeGetCurrent() - t0) * 1000
        }
        if made == nil, let px = frame.decodedPixels(i), info.w > 0, info.h > 0 {
            let bytes = [UInt8](px)
            if highQuality {
                if let t = upload(levels: RHLEMipChain.build(w: info.w, h: info.h, rgba: bytes)) {
                    made = Entry(texture: t, substituted: false, mipmapped: true, lastFrame: self.frame)
                }
            } else if let t = upload(w: info.w, h: info.h, bytes: bytes, mipmapped: false) {
                made = Entry(texture: t, substituted: false, mipmapped: false, lastFrame: self.frame)
            }
        }
        if let e = made { entries[info.key] = e }
        return made
    }

    /// Dev trace (RUSH_HLE_TRACE=tex at a RUSH_SHOT): the keys of `frame` the pack or resources folder replaces, with how many of
    /// them are resident as replacements, and one line per replaced key resident with the game's own texels instead.
    public func replacementReport(_ frame: RHLEFrame) -> String {
        var replaced = 0, resident = 0, lines: [String] = []
        for info in Set(frame.textures.map { $0.key }).sorted() {
            guard let f = replacementFile(info) else { continue }
            replaced += 1
            guard let e = entries[info] else { continue }
            if e.substituted { resident += 1 } else {
                lines.append(String(format: "  %016llX -> %@ resident with the game's texels (%dx%d)", info, f.lastPathComponent,
                                    e.texture.width, e.texture.height))
            }
        }
        return "[tex] highQuality \(highQuality): \(replaced) replaced keys in the frame, \(resident) resident as replacements, "
            + "\(lines.count) with the game's texels\n" + lines.joined(separator: "\n")
    }

    /// Texture-table entry `i` of `frame` as an image, resolved as texture(_:of:) resolves it (the replacement, else the decoded
    /// texels), with its N64 size and address modes: the round sky's seams (RHLESkySeams) sample it on the CPU.
    func image(_ i: Int, of frame: RHLEFrame) -> RHLESkyImage? {
        guard i >= 0, i < frame.textures.count else { return nil }
        let info = frame.textures[i]
        guard info.w > 0, info.h > 0 else { return nil }
        if let f = replacementFile(info.key),
           let img = decoded.withLock({ $0[f.path] }).map({ (w: $0.w, h: $0.h, rgba: $0.rgba) }) ?? RHLEImage.loadPNG(f) {
            return RHLESkyImage(w: img.w, h: img.h, rgba: img.rgba, texW: info.w, texH: info.h, modeS: info.modeS, modeT: info.modeT)
        }
        guard let px = frame.decodedPixels(i) else { return nil }
        return RHLESkyImage(w: info.w, h: info.h, rgba: [UInt8](px), texW: info.w, texH: info.h, modeS: info.modeS, modeT: info.modeT)
    }

    /// The round sky's padded panel textures (RHLESkySeams), by plan key, with the frame each was last used in.
    private var skyPanels: [UInt64: (texture: MTLTexture, lastFrame: UInt64)] = [:]
    /// Panels being padded on a background queue, and the mip chains made there (empty: could not be made) waiting for upload.
    private var skyPanelsPending: Set<UInt64> = []
    private let skyPanelsMade = RHLELocked<[UInt64: [RHLEMipChain.Level]]>([:])
    /// Pad panels on the calling thread (offscreen renders: the one frame drawn has them); otherwise on a background queue,
    /// the panel drawn from its own texture until its padded one is ready (a pack's panel takes some milliseconds).
    public var padSkyPanelsInline = false

    private func dropSkyPanels() {
        skyPanels.removeAll()
        skyPanelsPending.removeAll()
        skyPanelsMade.withLock { $0.removeAll() }
    }

    /// The padded texture of a sky panel plan, nil while it is being made (or cannot be).
    func skyPanelTexture(_ plan: RHLESkySeams.Plan, dome: RHLESkyDome, frame f: RHLEFrame) -> MTLTexture? {
        if let e = skyPanels[plan.key] { skyPanels[plan.key] = (e.texture, frame); return e.texture }
        if let levels = skyPanelsMade.withLock({ $0.removeValue(forKey: plan.key) }) {
            guard let t = upload(levels: levels) else { return nil }   // an empty chain stays pending: not tried again
            skyPanelsPending.remove(plan.key)
            skyPanels[plan.key] = (t, frame)
            return t
        }
        guard !skyPanelsPending.contains(plan.key) else { return nil }
        // the images of the panel's texture and its neighbours', taken now (the frame's texels go with the frame)
        var images: [Int: RHLESkyImage] = [:]
        for t in plan.panel + plan.neighbours {
            let tex = dome.triangles[t].texture
            if images[tex] == nil, let img = image(tex, of: f) { images[tex] = img }
        }
        let make = { () -> [RHLEMipChain.Level] in
            guard let img = RHLESkySeams.padded(plan, dome: dome, image: { images[$0] }) else { return [] }
            return RHLEMipChain.build(w: img.w, h: img.h, rgba: img.rgba)
        }
        skyPanelsPending.insert(plan.key)
        if padSkyPanelsInline {
            let levels = make()
            skyPanelsMade.withLock { $0[plan.key] = levels }
            return skyPanelTexture(plan, dome: dome, frame: f)
        }
        let key = plan.key, generation = decodeGeneration.withLock { $0 }
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let levels = make()
            guard let self = self, self.decodeGeneration.withLock({ $0 }) == generation else { return }
            self.skyPanelsMade.withLock { $0[key] = levels }
        }
        return nil
    }

    /// High quality: the shared texture of replacement file `f`, its mip chain from the background decode (or built now).
    func sharedTexture(_ f: URL) -> MTLTexture? {
        if let t = fileTextures[f.path] { return t }
        var levels = decoded.withLock { $0[f.path]?.levels } ?? []
        if levels.isEmpty, let img = RHLEImage.loadPNG(f) { levels = RHLEMipChain.build(w: img.w, h: img.h, rgba: img.rgba) }
        guard let t = upload(levels: levels) else { return nil }
        fileTextures[f.path] = t
        stats.substituted += 1
        stats.substitutedBytes += levels[0].w * levels[0].h * 4
        return t
    }

    /// A texture with every level of `levels` (level 0 first).
    func upload(levels: [RHLEMipChain.Level]) -> MTLTexture? {
        guard let l0 = levels.first, l0.w > 0, l0.h > 0 else { return nil }
        let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: l0.w, height: l0.h, mipmapped: levels.count > 1)
        d.mipmapLevelCount = levels.count
        d.usage = .shaderRead
        guard let t = device.makeTexture(descriptor: d) else { return nil }
        for (k, l) in levels.enumerated() {
            l.rgba.withUnsafeBytes { t.replace(region: MTLRegionMake2D(0, 0, l.w, l.h), mipmapLevel: k, withBytes: $0.baseAddress!, bytesPerRow: l.w * 4) }
        }
        return t
    }

    func upload(w: Int, h: Int, bytes: [UInt8], mipmapped: Bool) -> MTLTexture? {
        let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: w, height: h, mipmapped: mipmapped)
        d.usage = .shaderRead
        guard let t = device.makeTexture(descriptor: d) else { return nil }
        bytes.withUnsafeBytes { t.replace(region: MTLRegionMake2D(0, 0, w, h), mipmapLevel: 0, withBytes: $0.baseAddress!, bytesPerRow: w * 4) }
        if mipmapped { pendingMipmaps.append(t) }
        return t
    }
}
