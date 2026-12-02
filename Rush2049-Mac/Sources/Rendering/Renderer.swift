import Metal
import MetalKit
import Foundation
import GameCoreBridge

// MARK: - Renderer
//
// ONE view (owner decision 2026-11-11, "One renderer"): the
// game's own F3DEX2 frame display list, the gfx task that the booted game's scheduler starts (gcb_hle_probe / gcb_hle_snapshot ->
// game/render rdl_run_frame), drawn by Sources/RenderHLE (RHLERenderer) into the MTKView. Labelled on screen.
// Kept from the live path: per-object model replacement (models/<OBJ>.glb,
// RHLEModels), texture replacement (textures/<KEY>.png, RHLETextureCache) and
// draw-time interpolation (HLEView below, I toggles, RUSH_HLE_INTERP=0 off).
//
// Removed: the extracted-mesh "stand-in" scene (SceneAssets: whole
// venue / car meshes placed at mirror poses with a host chase camera), its
// pose interpolator (Interp.swift), its Metal shader and the view switch
// (G key / RUSH_RENDER). The older Track-1 path (textures.json, track1.json)
// went before that.

/// Draw-time interpolation clock of the live view (references/display-lists-and-textures.md/061 P6):
/// which two game frames are blended at a display refresh, and how far.
/// Pure bookkeeping on the frames' end ticks (gcb_live_frame_tick), shared by
/// HLEView and RUSH_SELFTEST=interp. Presentation only.
///  - a pair = the last two frames pushed, both LIVE (source 1), same session
///    (gcb_session), the newer ended at a later tick;
///  - present time T = gcb ticks + the accumulator fraction (Game.updateRace);
///    f = clamp((T - lag - t1) / (t1 - t0), 0, 1): the newest frame is reached
///    one game-frame interval after it was ended;
///  - arrival lag: a frame reaches the view only after its off-thread build
///    (interpretation + texture decode), i.e. some ticks after the game ended
///    it; the clock runs that much behind (EMA of the measured lag), so each new
///    pair starts near f = 0 instead of arriving already at f = 1.
struct LiveBlendClock {
    struct Stamp: Equatable { let tick: Int; let source: Int32; let session: Int }
    private(set) var prev: Stamp?, cur: Stamp?
    private(set) var arrivalLag: Double = 0
    private var lastPresent: Double?

    /// the present time of this display refresh (nil: no blending this refresh)
    mutating func present(_ T: Double?) { if let T = T { lastPresent = T } }

    /// a newly built frame arrived
    mutating func push(_ s: Stamp) {
        if let T = lastPresent, s.source == 1 {
            let sample = max(0, T - Double(s.tick))
            arrivalLag = cur == nil ? sample : arrivalLag + 0.2 * (sample - arrivalLag)
        }
        prev = cur
        cur = s
    }

    var pairable: Bool {
        guard let p = prev, let c = cur else { return false }
        return p.source == 1 && c.source == 1 && c.tick > p.tick && p.session == c.session
    }

    func factor(at T: Double?) -> Double? {
        guard let T = T, pairable, let p = prev, let c = cur else { return nil }
        return min(1, max(0, (T - arrivalLag - Double(c.tick)) / Double(c.tick - p.tick)))
    }
}

/// HLE display path: game/render draw list -> RenderHLE -> MTKView.
/// Probe (fast, main thread, every `every` frames) -> on a new content hash,
/// build (texture decode + references/display-lists-and-textures.md keys, on a copy of the mirror) and parse
/// the packed "RDLF" blob on a background queue -> RHLERenderer.encode() into
/// the MTKView's own render pass every frame (references/display-lists-and-textures.md app API).
final class HLEView {
    /// The game states of a race under way (gcb_game_state): its first frame, racing (the pause menu included).
    static let raceFirstFrameState: UInt32 = 0x0020_0000, racingState: UInt32 = 0x0040_0000
    let rhle: RHLERenderer
    private let queue = DispatchQueue(label: "rush.hle", qos: .userInitiated)
    private var hash: UInt64 = 0
    private var shownHash: UInt64 = 0
    private(set) var task: UInt32 = 0
    private(set) var source: Int32 = 0
    private(set) var draws = 0
    private(set) var frame: RHLEFrame?
    private var lastProbe = -1000
    private var building = false
    private(set) var builds = 0
    private(set) var buildMs: Double = 0     // last background build (interp + texture decode + RDLF parse)
    private var lastStats = RHLERenderStats()

    // Draw-time interpolation (references/display-lists-and-textures.md/061 P6): the last two
    // built game frames (blend copies from gcb_hle_build_ex) and the gcb tick
    // each was ended at. Presentation only.
    struct Built { let frame: RHLEFrame; let blend: UnsafeMutableRawPointer?; let tick: Int; let source: Int32; let session: Int }
    private var prevB: Built?, curB: Built?
    var interpEnabled = true      // Renderer.interpEnabled sets it (I key, RUSH_HLE_INTERP)
    private(set) var blendStats = GcbBlendStats()
    private(set) var lastFactor: Double = 1
    private var vbuf = Data()
    private let traceInterp = ProcessInfo.processInfo.environment["RUSH_HLE_TRACE"] == "interp"
    private var encodes = 0, blendedEncodes = 0
    private let perfLog = ProcessInfo.processInfo.environment["RUSH_PERF"] == "1"
    private var perfAcc: Double = 0, perfN = 0, perfLast: Double = 0, perfGapMax: Double = 0, perfT0: Double = 0
    /// RUSH_PERF_LOG=<file> (dev): one line per frame, "encode_ms frame_gap_ms model_build_ms update_ms drawable_wait_ms fields
    /// texture_misses substitute_ms substituted environment_ms", for frame-time percentiles (update: Game.update on the main thread; drawable wait:
    /// MTKView.currentDrawable; fields: VI fields granted; textures made this refresh, the time reading and uploading replacements, how many; environment: encoding the car reflections' cube face)
    private let perfFrameLog: FileHandle? = ProcessInfo.processInfo.environment["RUSH_PERF_LOG"].flatMap { path in
        FileManager.default.createFile(atPath: path, contents: nil)
        return FileHandle(forWritingAtPath: path)
    }
    private var perfFrameLast: Double = 0
    private var perfMissesLogged = 0, perfSubstitutedLogged = 0, perfSubstituteMsLogged = 0.0

    init?(device: MTLDevice) {
        guard let r = RHLERenderer(device: device, colorFormat: .bgra8Unorm, depthFormat: .depth32Float,
                                   resources: ResourceFolder.url) else { return nil }
        rhle = r
        rhle.paintIndex = { color in let k = Int(gcb_paint_index(color)); return k >= 0 ? k : nil }
        r.models.buildsInBackground = true      // a model (GLB read, car repaint) never holds up a frame
        if let pack = AppSettings.pack {
            r.texturePack = pack
            r.modelPack = pack
            FileHandle.standardError.write(Data("[pack] \(pack.path): \(r.textures.texturePackCount) texture keys, \(r.models.packCount) models\n".utf8))
        }
    }
    deinit { if let b = prevB?.blend { gcb_hle_blend_free(b) }; if let b = curB?.blend { gcb_hle_blend_free(b) } }

    // MARK: the high-quality look (RHLELook)

    /// The look over the high-quality view in a race (AppSettings.look); made on first use.
    private(set) lazy var look = RHLELook(renderer: rhle)
    var lookEnabled = false
    /// This refresh's vertex records (the draw-time interpolation, nil: the frame's own) and the same 1/60 s earlier.
    private var refreshVertices: Data?
    /// The frame this refresh draws: the older frame of the pair while the refresh blends (its draw list moved toward the newer frame,
    /// blendedVertices), else the newest frame as built.
    private var refreshFrame: RHLEFrame?
    private var previousVertices = Data()
    /// The motion's other end for the frame drawn: its vertices at the other frame of the pair's transforms, per frame pair.
    private var pairStart: (frame: RHLEFrame, vertices: Data)?
    /// The older frame's blend copy matched against the newer (the blend), the newer's against the older (the newest frame's motion).
    private var pairMatched = false
    private var newerMatched = false
    /// VI fields between the last two built frames (the game frame's length; a new frame about every 2 fields).
    private var fieldsPerFrame = 2
    private var lastBuildField = -1
    private var lastRefreshTime = 0.0
    private var lookDrawn = false
    private var lastShown: (Int, Double)?

    /// The positions 1/60 s before `current` (the refresh's vertices), from the game's own interpolation between the last two frames:
    /// each vertex moves by (the pair's newer pose - its older pose) per game frame, a game frame being `fieldsPerFrame` 1/60 s. `f` is
    /// the frame drawn: the older one moved toward the newer, or the newest as built. nil: no pair (the first frame, a cut).
    private func previousPositions(current: Data, frame f: RHLEFrame) -> Data? {
        guard let p = prevB, let c = curB, let pb = p.blend, let cb = c.blend, current.count == f.vertexData.count else { return nil }
        let fromOlder = f === p.frame && pairMatched
        guard fromOlder || f === c.frame else { return nil }
        if pairStart?.frame !== f {
            if !fromOlder && !newerMatched { var st = GcbBlendStats(); gcb_hle_blend_match(pb, cb, &st); newerMatched = true }
            let n = Int(gcb_hle_blend_nverts(fromOlder ? pb : cb)) * RHLEFrame.vertexStride
            guard n == f.vertexData.count else { return nil }
            var end = Data(count: n)
            var st = GcbBlendStats()
            // the older frame's vertices at the newer frame's transforms, or the newer frame's at the older frame's
            let rc = end.withUnsafeMutableBytes {
                fromOlder ? gcb_hle_blend_verts(cb, pb, 0, $0.baseAddress!.assumingMemoryBound(to: UInt8.self), n, &st)
                          : gcb_hle_blend_verts(pb, cb, 0, $0.baseAddress!.assumingMemoryBound(to: UInt8.self), n, &st)
            }
            guard rc >= 0 else { return nil }
            pairStart = (f, end)
        }
        guard let other = pairStart?.vertices else { return nil }
        let step = 1 / Float(max(1, fieldsPerFrame))
        if previousVertices.count != current.count { previousVertices = Data(count: current.count) }
        let stride = RHLEFrame.vertexStride, count = current.count / stride
        let older = fromOlder ? f.vertexData : other, newer = fromOlder ? other : f.vertexData
        previousVertices.withUnsafeMutableBytes { (out: UnsafeMutableRawBufferPointer) in
            current.withUnsafeBytes { (cur: UnsafeRawBufferPointer) in
                older.withUnsafeBytes { (a: UnsafeRawBufferPointer) in
                    newer.withUnsafeBytes { (b: UnsafeRawBufferPointer) in
                        out.baseAddress!.copyMemory(from: cur.baseAddress!, byteCount: current.count)
                        for v in 0..<count {
                            let o = out.baseAddress!.advanced(by: v * stride).assumingMemoryBound(to: Float.self)
                            let pa = a.baseAddress!.advanced(by: v * stride).assumingMemoryBound(to: Float.self)
                            let pb = b.baseAddress!.advanced(by: v * stride).assumingMemoryBound(to: Float.self)
                            for k in 0..<4 { o[k] -= (pb[k] - pa[k]) * step }
                        }
                    }
                }
            }
        }
        return previousVertices
    }

    /// A built frame's views (gcb_hle_snapshot_views: the eyes it was drawn with), for the model trees.
    static func setViews(_ f: RHLEFrame, _ v: GcbFrameViews) {
        let eyes = [v.eye.0, v.eye.1, v.eye.2, v.eye.3].prefix(Int(max(0, min(4, v.count))))
        f.viewEyes = eyes.map { SIMD3($0.0, $0.1, $0.2) }
        f.mirrored = v.mirrored != 0
    }

    /// The track's paths (gcb_track_path: the minimap's route, then the AI's route lists) as x / z polylines, for the model trees.
    static func trackPaths() -> [[SIMD2<Float>]] {
        var xz = [Float](repeating: 0, count: 2 * 4096)
        return (0..<5).map { path in
            let n = Int(gcb_track_path(Int32(path), &xz, 4096))
            return (0..<n).map { SIMD2(xz[2 * $0], xz[2 * $0 + 1]) }
        }
    }

    /// High quality in a race: draw the 3D view with the look into its own targets, in `commandBuffer` before the app's pass (the HUD
    /// pass, encode(into:), then draws the result and the HUD). False: the frame is drawn without the look.
    func encodeLook(_ commandBuffer: MTLCommandBuffer, width: Int, height: Int, presentTick: Double?) -> Bool {
        lookDrawn = false
        guard lookEnabled, rhle.config.highQuality, rhle.config.raceLayout, let newest = frame else { return false }
        let verts = blendedVertices(presentTick: presentTick)
        var info = GcbViewLook()
        gcb_view_look(&info)
        look.venueIndex = Int(info.venue)
        look.speed = info.speed
        look.boosting = info.boost_pad != 0
        let now = CACurrentMediaTime()
        look.refreshInterval = lastRefreshTime > 0 ? min(0.1, now - lastRefreshTime) : 1.0 / 60
        if syncBuild { look.refreshInterval = 1.0 / 60 }   // fixed-step runs: one field per refresh
        lastRefreshTime = now
        let f = refreshFrame ?? newest   // the frame this refresh draws (blendedVertices)
        let prev = previousPositions(current: verts ?? f.vertexData, frame: f)
        // how far the picture moved since the last refresh, in fields: whole game frames since then, and the change of the blend factor
        let shown = (builds, lastFactor)
        if let last = lastShown {
            look.shownFields = Float(Double(shown.0 - last.0) + (shown.1 - last.1)) * Float(fieldsPerFrame)
        }
        lastShown = shown
        lookDrawn = look.encode(f, vertices: verts, previous: prev, commandBuffer: commandBuffer, width: width, height: height)
        return lookDrawn
    }

    /// Fixed-step runs (RUSH_SHOT, RUSH_FIXEDSTEP, RUSH_AUTOPILOT): the frame is taken at a fixed point of the game's timeline and built before it is
    /// drawn. `latch` runs while the game thread waits at the retrace of the field the app granted last (Game.updateBoot, between
    /// gcb_boot_wait_field and gcb_boot_tick): the newest gfx task started before that retrace. The asynchronous build of the default path shows
    /// whichever build finished last, a game frame behind or not depending on how long the build took.
    private var latched: (snap: UnsafeMutableRawPointer?, task: UInt32, hash: UInt64, source: Int32)?
    func latch() {
        if let l = latched { gcb_hle_snapshot_free(l.snap); latched = nil }
        var h: UInt64 = 0
        draws = Int(gcb_hle_probe(&h, &task, &source))
        hash = h
        guard draws > 0, h != shownHash else { return }
        latched = (gcb_hle_snapshot(), task, h, source)
    }
    private func buildLatched() {
        guard let l = latched else { return }
        latched = nil
        let t0 = CACurrentMediaTime()
        var blob: UnsafeMutablePointer<UInt8>? = nil
        var len = 0
        var bh: UnsafeMutableRawPointer? = nil
        var views = GcbFrameViews()
        gcb_hle_snapshot_views(l.snap, &views)
        _ = gcb_hle_build_ex(l.snap, l.task, &blob, &len, &bh)
        let data = blob.map { Data(bytes: $0, count: len) }
        gcb_hle_free(blob)
        if let p = ProcessInfo.processInfo.environment["RUSH_HLE_RDLF"], let d = data { try? d.write(to: URL(fileURLWithPath: p)) }   // dev: the last frame built
        buildMs = (CACurrentMediaTime() - t0) * 1000
        if let f = data.flatMap({ try? RHLEFrame(packed: $0) }) {
            HLEView.setViews(f, views)
            frame = f; builds += 1
            push(Built(frame: f, blend: bh, tick: 0, source: l.source, session: 0))
        } else if let bh = bh { gcb_hle_blend_free(bh) }
        shownHash = l.hash
    }
    var syncBuild = false

    func update(frameNo: Int, every: Int = 30) {
        // the model trees' clock and the track's paths: every refresh, in a race or not (the attract demo draws without the look)
        rhle.forest.frameNumber = frameNo
        var info = GcbViewLook()
        gcb_view_look(&info)
        rhle.forest.setTrackPaths(info.venue < 6 ? HLEView.trackPaths() : [])   // a race track's paths (venues 0-5); an arena keeps every tree
        if syncBuild { buildLatched(); return }
        guard !building else { return }
        let every = 1   // the boot path: probe at every display frame (a new game frame about every 2 fields)
        if frameNo - lastProbe >= every {
            lastProbe = frameNo
            var h: UInt64 = 0
            draws = Int(gcb_hle_probe(&h, &task, &source))
            hash = h
            if ProcessInfo.processInfo.environment["RUSH_HLE_TRACE"] == "1" {
                FileHandle.standardError.write(Data(String(format: "[hle] frame %d probe: task %08X src %d draws %d hash %016llx\n", frameNo, task, source, draws, h).utf8))
            }
        }
        guard draws > 0, hash != shownHash else { return }
        building = true
        let snap = gcb_hle_snapshot(), t = task, h = hash, src = source, tick = 0, sess = 0   // no live-build clock: the boot path has no draw-time interpolation pairs
        queue.async { [weak self] in
            let t0 = CACurrentMediaTime()
            var blob: UnsafeMutablePointer<UInt8>? = nil
            var len = 0
            var bh: UnsafeMutableRawPointer? = nil
            var views = GcbFrameViews()
            gcb_hle_snapshot_views(snap, &views)
            _ = gcb_hle_build_ex(snap, t, &blob, &len, &bh)
            let data = blob.map { Data(bytes: $0, count: len) }
            gcb_hle_free(blob)
            let f = data.flatMap { try? RHLEFrame(packed: $0) }
            if let f = f { HLEView.setViews(f, views) }
            let ms = (CACurrentMediaTime() - t0) * 1000
            DispatchQueue.main.async {
                guard let self = self else { if let bh = bh { gcb_hle_blend_free(bh) }; return }
                self.buildMs = ms
                if let f = f {
                    self.frame = f; self.builds += 1
                    self.push(Built(frame: f, blend: bh, tick: tick, source: src, session: sess))
                    // dev: RUSH_HLE_DUMP=out.png also renders the frame offscreen (RHLERenderer.render)
                    if let p = ProcessInfo.processInfo.environment["RUSH_HLE_DUMP"], let px = self.rhle.render(f, width: 640, height: 476) {
                        _ = RHLEImage.writePNG(URL(fileURLWithPath: p), w: 640, h: 476, rgba: px)
                        let nz = (0..<min(f.textures.count, 50)).filter { (f.decodedPixels($0)?.count ?? 0) > 0 }.count
                        FileHandle.standardError.write(Data("[hle] offscreen dump \(p); textures \(f.textures.count), first-50 with pixels \(nz)\n".utf8))
                    }
                } else if let bh = bh { gcb_hle_blend_free(bh) }
                self.shownHash = h
                self.building = false
            }
        }
    }

    /// Keep the last two built frames; match the newer against the older.
    private(set) var clock = LiveBlendClock()
    var arrivalLag: Double { clock.arrivalLag }
    private func push(_ b: Built) {
        var bi = GcbBootInfo(); gcb_boot_info(&bi)
        let field = Int(bi.field)
        if lastBuildField >= 0 && field > lastBuildField { fieldsPerFrame = min(4, max(1, field - lastBuildField)) }
        lastBuildField = field
        pairStart = nil; pairMatched = false; newerMatched = false
        clock.push(.init(tick: b.tick, source: b.source, session: b.session))
        if let old = prevB?.blend { gcb_hle_blend_free(old) }
        prevB = curB
        curB = b
        blendStats = GcbBlendStats()
        // the pair is drawn from the older frame's draw list moved toward the newer (blendedVertices): the older matched against the newer
        if clock.pairable, let pb = prevB?.blend, let cb = b.blend { gcb_hle_blend_match(cb, pb, &blendStats); pairMatched = true }
        newFrameRefresh = true
    }

    /// Blend factor for present time T (LiveBlendClock); nil = draw the newest frame as is.
    func factor(at T: Double?) -> Double? {
        guard interpEnabled, prevB?.blend != nil, curB?.blend != nil else { return nil }
        return clock.factor(at: T)
    }

    /// This refresh's vertex records: the draw-time interpolation at present time T (nil: the newest frame as is). Fixed-step runs with
    /// RUSH_SHOT_INTERP=1 (clips): the refresh a new game frame arrives shows the half-way point from the one before (60 distinct
    /// images a second, one field late).
    private var newFrameRefresh = false
    private let fixedStepInterp = ProcessInfo.processInfo.environment["RUSH_SHOT_INTERP"] == "1"
    private func blendedVertices(presentTick: Double?) -> Data? {
        defer { newFrameRefresh = false }
        lastFactor = 1
        clock.present(presentTick)
        var k = factor(at: presentTick)
        if k == nil && syncBuild && fixedStepInterp && newFrameRefresh && interpEnabled { k = 0.5 }
        rhle.forest.shownEyes = nil
        refreshFrame = frame
        // Between the two frames the older frame's draw list is drawn, its vertices moved toward the newer frame's transforms (factor t).
        // Each frame's list holds what the game drew for its own camera: the newer frame's, drawn from a camera up to a frame behind it,
        // left out the road just behind its camera, which the earlier camera still sees at the bottom of the screen (a flat area of the
        // clear colour; Rush2049-Win/src/hle.c hle_draw has the measurements). Moving forward from the older frame shows less near the camera.
        guard let t = k, t < 1, let p = prevB, let c = curB, let pb = p.blend, let cb = c.blend, c.frame === frame else { refreshVertices = nil; return nil }
        if !pairMatched { var st = GcbBlendStats(); gcb_hle_blend_match(cb, pb, &st); pairMatched = true }
        let n = Int(gcb_hle_blend_nverts(pb)) * RHLEFrame.vertexStride
        guard n == p.frame.vertexData.count else { refreshVertices = nil; return nil }
        if vbuf.count != n { vbuf = Data(count: n) }
        var st = GcbBlendStats()
        let rc = vbuf.withUnsafeMutableBytes { gcb_hle_blend_verts(cb, pb, Float(1 - t), $0.baseAddress!.assumingMemoryBound(to: UInt8.self), n, &st) }
        guard rc >= 0 else { refreshVertices = nil; return nil }
        refreshFrame = p.frame
        lastFactor = t; blendStats.verts_blended = st.verts_blended
        // the views' eyes where the blended matrices put them (the model trees' place in the game's world)
        if p.frame.viewEyes.count == c.frame.viewEyes.count, p.frame.mirrored == c.frame.mirrored {
            rhle.forest.shownEyes = zip(p.frame.viewEyes, c.frame.viewEyes).map { simd_mix($0, $1, SIMD3(repeating: Float(t))) }
        }
        refreshVertices = vbuf
        return vbuf
    }

    /// Draw into the app's render pass (colour bgra8 + depth32F, drawable size).
    /// `presentTick`: gcb ticks + fraction at this display refresh (nil = no blend).
    func encode(into enc: MTLRenderCommandEncoder, width: Int, height: Int, presentTick: Double? = nil, times: FrameTimes = FrameTimes()) {
        guard let newest = frame else { return }
        applyLayout(width: width, height: height)
        gcb_hle_set_aspect(max(rhle.config.aspect, 4.0 / 3.0 * (rhle.config.raceLayout ? rhle.layoutViewWidening : 1)))   // game/render host view (x clip), next build
        // the look's FOV kick and shake show past the game's frustum: the next build's x and y clip widened by the view margin
        gcb_hle_set_view_margin(lookEnabled && rhle.config.raceLayout ? RHLELook.viewMargin : 1)
        rhle.stats = RHLERenderStats()
        let verts = lookDrawn ? refreshVertices : blendedVertices(presentTick: presentTick)
        let f = refreshFrame ?? newest   // the frame this refresh draws (blendedVertices)
        if traceInterp {
            encodes += 1
            if verts != nil { blendedEncodes += 1 }
            if encodes % 120 == 0 {
                FileHandle.standardError.write(Data(String(format: "[hle] interp: %d of the last 120 refreshes blended; arrival lag %.2f ticks; last f=%.2f, %u/%u vertices, states %u (id %u near %u slot %u new %u snap %u)\n",
                    blendedEncodes, arrivalLag, lastFactor, blendStats.verts_blended, blendStats.verts, blendStats.xforms, blendStats.by_identity,
                    blendStats.by_nearest, blendStats.by_slot, blendStats.unmatched, blendStats.snapped).utf8))
                blendedEncodes = 0
            }
        }
        let xt0 = CACurrentMediaTime()
        if lookDrawn { look.encodeHUD(f, vertices: verts, into: enc, width: width, height: height) }
        else { rhle.encode(f, into: enc, width: width, height: height, vertices: verts) }
        lookDrawn = false
        lastStats = rhle.stats
        if let log = perfFrameLog {
            let now = CACurrentMediaTime()
            let gap = perfFrameLast > 0 ? xt0 - perfFrameLast : 0
            perfFrameLast = xt0
            let ts = rhle.textures.stats
            log.write(Data(String(format: "%.3f %.3f %.3f %.3f %.3f %d %d %.3f %d %.3f\n", (now - xt0) * 1000, gap * 1000, rhle.models.takeBuildTime() * 1000,
                                  times.updateMs, times.drawableWaitMs, times.fields, ts.misses - perfMissesLogged,
                                  ts.substituteMs - perfSubstituteMsLogged, ts.substituted - perfSubstitutedLogged, environmentMs).utf8))
            perfMissesLogged = ts.misses; perfSubstituteMsLogged = ts.substituteMs; perfSubstitutedLogged = ts.substituted
        }
        if perfLog {   // RUSH_PERF=1: CPU time of the frame encode + audio underruns (dev)
            perfAcc += CACurrentMediaTime() - xt0; perfN += 1
            if perfLast > 0 { perfGapMax = max(perfGapMax, xt0 - perfLast) }; perfLast = xt0
            if perfN == 240 {
                let ts = rhle.textures.stats
                FileHandle.standardError.write(Data(String(format: "[perf] encode %.2f ms/frame avg over 240, max frame gap %.1f ms, %.1f fps; audio underrun frames %u, dropped %u, buffered %d; textures resident %d; replacements loaded %d (%.1f MB RGBA, %.1f ms reading + uploading)\n", perfAcc / 240 * 1000, perfGapMax * 1000, 240 / max(1e-6, xt0 - perfT0), gcb_audio_underruns(), gcb_audio_dropped(), gcb_audio_buffered(), ts.resident, ts.substituted, Double(ts.substitutedBytes) / 1048576, ts.substituteMs).utf8))
                perfAcc = 0; perfN = 0; perfGapMax = 0; perfT0 = xt0
            }
        }
    }

    /// The renderer's layout for a width x height target: widescreen (3D widened, 2D 4:3 centred); with high quality, in a race,
    /// the widescreen race layout (HUD at the edges, split-screen views widened), elsewhere the front end's background across the
    /// sides, blurred (RHLEBackdrop).
    private func applyLayout(width: Int, height: Int) {
        rhle.config.aspect = Float(width) / Float(max(height, 1))
        let state = gcb_game_state()
        rhle.config.raceLayout = rhle.config.highQuality && (state == HLEView.raceFirstFrameState || state == HLEView.racingState)
        rhle.config.backdrop = rhle.config.highQuality && !rhle.config.raceLayout
    }

    /// High quality, a front-end screen on a wide target: its background drawn into the 4:3 picture the sides extend (before the
    /// main pass).
    func updateBackdrop(_ commandBuffer: MTLCommandBuffer, width: Int, height: Int) {
        guard let f = frame else { return }
        applyLayout(width: width, height: height)
        rhle.updateBackdrop(f, commandBuffer: commandBuffer, width: width, height: height)
    }

    /// Car paint reflections (high quality): one face of the environment around the player's car, before the main pass.
    func updateEnvironment(_ commandBuffer: MTLCommandBuffer) {
        guard let f = frame else { return }
        let t0 = CACurrentMediaTime()
        rhle.updateEnvironment(f, commandBuffer: commandBuffer)
        environmentMs = (CACurrentMediaTime() - t0) * 1000
    }
    private var environmentMs = 0.0

    var label: String {
        if frame == nil { return draws > 0 ? "HLE: building frame from the game DL (texture decode)..." : "HLE: no gfx task started yet" }
        let src = "BOOT: the frame the game's own scheduler started (boot_run)"
        let ip = interpEnabled ? String(format: "  interp f=%.2f (states %u: id %u slot %u new %u snap %u 2d %u)", lastFactor, blendStats.xforms,
                                        blendStats.by_identity, blendStats.by_slot, blendStats.unmatched, blendStats.snapped, blendStats.screen2d)
                               : "  interp off"
        return String(format: "HLE: task %08X, %d draws, %d tris, %d tex (%d from resources), %d builds (%.0f ms) - %@%@",
                      task, draws, lastStats.triangles, lastStats.texturesBound, lastStats.texturesSubstituted, builds, buildMs, src, ip)
    }
}


/// Where a display refresh's main-thread time went (RUSH_PERF_LOG columns 4-6).
struct FrameTimes {
    var updateMs = 0.0
    var drawableWaitMs = 0.0
    var fields = 0
}

class Renderer {
    var frameTimes = FrameTimes()
    /// RUSH_PRESENT_LOG=<file> (dev): when each drawable reached the screen (MTLDrawable.presentedTime, seconds; 0 = not shown), one
    /// line per refresh, written at exit (the on-glass cadence; RUSH_PERF_LOG's gaps are the main thread's)
    private let presentLogPath = ProcessInfo.processInfo.environment["RUSH_PRESENT_LOG"]
    private var presentTimes: [Double] = []
    private let presentLock = NSLock()
    func writePresentLog() {
        guard let path = presentLogPath else { return }
        presentLock.lock(); let t = presentTimes; presentLock.unlock()
        try? t.map { String(format: "%.6f", $0) }.joined(separator: "\n").write(toFile: path, atomically: true, encoding: .utf8)
    }
    let device: MTLDevice
    let commandQueue: MTLCommandQueue

    /// true while a game session is shown (race or the boot path); the menus
    /// of the Swift selector draw on the overlay over a cleared frame
    var active = false
    /// draw-time interpolation (I key; RUSH_HLE_INTERP=0 starts with it off)
    var interpEnabled = ProcessInfo.processInfo.environment["RUSH_HLE_INTERP"] != "0" {
        didSet { hle?.interpEnabled = interpEnabled }
    }
    private(set) var hle: HLEView?
    private var frameNo = 0
    /// gcb ticks + accumulator fraction at this display refresh (Game.updateRace);
    /// nil = no draw-time interpolation (boot path, fixed-step runs)
    var presentTick: Double?
    var hleLabel: String? { active ? (hle?.label ?? "HLE: renderer unavailable") : nil }
    /// High quality (AppSettings.highQuality; View > High Quality): 4x MSAA in the view, RHLEConfig.highQuality in the renderer,
    /// the view-side LOD / draw-distance scales in the game's view passes. Applied at the next refresh.
    var highQuality = AppSettings.highQuality
    static let highQualitySamples = 4
    /// Car paint reflections with high quality (RHLEReflections); RUSH_REFLECTIONS=0 turns them off (comparison frames, perf).
    static let reflections = ProcessInfo.processInfo.environment["RUSH_REFLECTIONS"] != "0"
    /// The look with high quality (AppSettings.look: glow and tone map, car shadows, wet roads, TAA, motion blur, FOV kick).
    var look = AppSettings.look
    static let lookTimes = ProcessInfo.processInfo.environment["RUSH_LOOK_TIMES"] == "1"
    static var appPassMs: [Double] = []
    static func recordAppPass(_ ms: Double) {
        appPassMs.append(ms)
        guard appPassMs.count % 60 == 0 else { return }
        let a = appPassMs.suffix(60).sorted()
        FileHandle.standardError.write(Data(String(format: "[look] app command buffer ms: median %.3f min %.3f\n", a[30], a[0]).utf8))
    }
    /// The round sky with high quality (RHLESkyDome); RUSH_ROUND_SKY=0 keeps the game's flat panels (comparison frames).
    static let roundSky = ProcessInfo.processInfo.environment["RUSH_ROUND_SKY"] != "0"
    /// Volumetric trees and forest walls with high quality (RHLEForest); RUSH_TREES3D=0 keeps the game's cards (comparison frames).
    static let trees3D = ProcessInfo.processInfo.environment["RUSH_TREES3D"] != "0"

    init() {
        device = MTLCreateSystemDefaultDevice()!
        commandQueue = device.makeCommandQueue()!
    }

    /// Fixed-step runs: build each frame from the gfx task latched at the field the game has reached (HLEView.latch); Game.updateBoot calls
    /// latchFrame while the game thread waits at that retrace.
    var syncBuild = false
    func latchFrame() {
        guard active, syncBuild else { return }
        if hle == nil { hle = HLEView(device: device); hle?.interpEnabled = interpEnabled }
        hle?.syncBuild = true
        hle?.latch()
    }

    /// Bring the view's sample count, the renderer and the game's view detail in line with `highQuality`. The MTKView makes its
    /// multisample colour / depth textures for the next drawable; the renderer's pipelines follow its sample count.
    private func applyQuality(_ view: MTKView) {
        let samples = highQuality ? Renderer.highQualitySamples : 1
        gcb_set_view_detail(highQuality ? 1 : 0)
        if let r = hle?.rhle {
            r.config.highQuality = highQuality
            r.config.reflections = Renderer.reflections
            hle?.lookEnabled = highQuality && look
            r.config.roundSky = Renderer.roundSky
            r.config.trees3D = Renderer.trees3D
            r.textures.highQuality = highQuality
            if r.sampleCount != samples { r.sampleCount = samples }
        }
        if view.sampleCount != samples { view.sampleCount = samples }
    }

    func render(_ view: MTKView) {
        frameNo += 1
        if view.sampleCount != (highQuality ? Renderer.highQualitySamples : 1) { applyQuality(view) }
        let waitStart = CACurrentMediaTime()
        let drawableNow = view.currentDrawable
        frameTimes.drawableWaitMs = (CACurrentMediaTime() - waitStart) * 1000
        guard let drawable = drawableNow, let commandBuffer = commandQueue.makeCommandBuffer(),
              let rpd = view.currentRenderPassDescriptor else { return }
        view.clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)
        rpd.colorAttachments[0].clearColor = view.clearColor
        if active {
            if hle == nil { hle = HLEView(device: view.device ?? device); hle?.interpEnabled = interpEnabled }
            hle?.update(frameNo: frameNo)
        }
        applyQuality(view)
        if active { hle?.updateEnvironment(commandBuffer) }   // high quality: one face of the car reflections' environment
        if active {   // high quality, a front-end screen: its background for the sides of a wide target
            hle?.updateBackdrop(commandBuffer, width: Int(view.drawableSize.width), height: Int(view.drawableSize.height))
        }
        if active {   // high quality in a race: the 3D view with the look, into its own targets (the pass below draws it and the HUD)
            _ = hle?.encodeLook(commandBuffer, width: Int(view.drawableSize.width), height: Int(view.drawableSize.height), presentTick: presentTick)
        }
        guard let enc = commandBuffer.makeRenderCommandEncoder(descriptor: rpd) else { return }
        if active {
            hle?.encode(into: enc, width: Int(view.drawableSize.width), height: Int(view.drawableSize.height), presentTick: presentTick, times: frameTimes)
        }
        // (menus: the overlay draws the ROM front end over a clear frame)
        enc.endEncoding()
        if presentLogPath != nil {
            drawable.addPresentedHandler { [weak self] d in
                guard let self = self else { return }
                self.presentLock.lock(); self.presentTimes.append(d.presentedTime); self.presentLock.unlock()
            }
        }
        if Renderer.lookTimes {   // RUSH_LOOK_TIMES=1 (dev): the GPU time of the app's own command buffer (the look's stages log their own)
            commandBuffer.addCompletedHandler { cb in
                let ms = (cb.gpuEndTime - cb.gpuStartTime) * 1000
                DispatchQueue.main.async { Renderer.recordAppPass(ms) }
            }
        }
        commandBuffer.present(drawable)
        commandBuffer.commit()

        if let shot = Screenshotter.shared.pending, let ov = Screenshotter.shared.overlay {
            commandBuffer.waitUntilCompleted()
            Screenshotter.shared.capture(texture: drawable.texture, overlay: ov)
            if ProcessInfo.processInfo.environment["RUSH_HLE_TRACE"] == "tex", let f = hle?.frame, let r = hle?.rhle {
                FileHandle.standardError.write(Data((r.textures.replacementReport(f) + "\n").utf8))
            }
            // dev: RUSH_SHOT_FRAME=1 also writes the shown frame's packed draw list as <shot>.frame/frame.rdlf (tools/render/rhle_render)
            if ProcessInfo.processInfo.environment["RUSH_SHOT_FRAME"] == "1", let f = hle?.frame {
                let dir = URL(fileURLWithPath: (shot as NSString).deletingPathExtension + ".frame")
                try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
                try? f.blob.write(to: dir.appendingPathComponent("frame.rdlf"))
            }
        }
    }
}
