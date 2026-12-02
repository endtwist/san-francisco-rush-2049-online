// RenderHLE — the high-quality look (NOT the N64's look; view only: it reads the game's frame and camera, never writes game state).
//
// With high quality and the look on, the app draws a race frame in passes from the same draw list (RHLERenderer.encode with a pass
// and a draw filter):
//   shadow  the cars' opaque draws from the sun into a 2048² depth map around the player's car (orthographic, ±1600 world units)
//   scene   the 3D view (not the HUD), single sample, into four targets (RHLELookShaders.swift): HDR colour (the game's additive
//           light times a gain), normal, motion + material, depth. The vertex shaders add the TAA jitter, the FOV kick on boost and
//           the camera shake; the motion is each vertex's position now minus 1/60 s earlier, from the game's own draw-time
//           interpolation (the camera's projection and eye and each object's transform, paired between game frames: the host's
//           previous positions, RHLELook.previousPositions), and a GLB / smoothed call's own motion
//   post    compute kernels: wet-road reflections (half resolution), light (highlights above 1, sun glow, car shadows, the
//           reflections, a little height fog), TAA, motion blur, bloom, tone map / grade -> `output`
//   HUD     in the app's own pass: the tone-mapped image with the scene's depth, then every draw that is not the 3D view, as without the look
// The game's own blob shadows under the cars are left out while the shadow map draws real ones.
// The GL / WebGL 2 port is Rush2049-Win/src/hle_look.c (fragment passes, the same steps and constants).

import Foundation
import Metal
import simd

public struct RHLELookEffects: OptionSet, Hashable {
    public let rawValue: Int
    public init(rawValue: Int) { self.rawValue = rawValue }
    public static let shadows = RHLELookEffects(rawValue: 1 << 0)      // car shadow map (RHLE_LOOK_SHADOWS)
    public static let reflections = RHLELookEffects(rawValue: 1 << 1)  // wet road (RHLE_LOOK_SSR)
    public static let fog = RHLELookEffects(rawValue: 1 << 2)          // height fog (RHLE_LOOK_FOG)
    public static let taa = RHLELookEffects(rawValue: 1 << 3)          // RHLE_LOOK_TAA
    public static let motionBlur = RHLELookEffects(rawValue: 1 << 4)   // RHLE_LOOK_MOTION
    public static let bloom = RHLELookEffects(rawValue: 1 << 5)        // HDR glow (RHLE_LOOK_BLOOM); the tone map always runs
    public static let fovKick = RHLELookEffects(rawValue: 1 << 6)
    public static let shake = RHLELookEffects(rawValue: 1 << 7)
    public static let all: RHLELookEffects = [.shadows, .reflections, .fog, .taa, .motionBlur, .bloom, .fovKick, .shake]
}

/// Per-venue look: the sun, fog, wetness and grade.
public struct RHLELookVenue {
    public var sunDirection = SIMD3<Float>(0.40, 0.70, 0.35)   // toward the sun, world (normalised on use)
    public var sunColor = SIMD3<Float>(1.0, 0.85, 0.65)
    public var sunGlow: Float = 0                              // a soft sun in the sky where the sun is (track 3)
    public var fogColor = SIMD3<Float>(0.75, 0.72, 0.68)
    public var fogDensity: Float = 1.0 / 160000                // per world unit
    public var fogHeightFalloff: Float = 1.0 / 1500
    public var fogMax: Float = 0.04
    public var wetness: Float = 0.25
    public var shadowStrength: Float = 0.42
    public var shadowTint = SIMD3<Float>(0.80, 0.86, 1.0)
    public var skyExpand: Float = 2.0          // how far above 1 the bright sky goes
    public var lightGain: Float = 2.0          // the game's additive light (glows, flames), in HDR
    public var surfaceExpand: Float = 0.6      // bright texels on geometry (neon, lamps)
    public var exposure: Float = 1.0
    public var contrast: Float = 1.05
    public var saturation: Float = 1.07
    public var shadowGrade = SIMD3<Float>(0.98, 1.0, 1.03)
    public var highlightGrade = SIMD3<Float>(1.03, 1.0, 0.96)
    public var bloomIntensity: Float = 0.07
    public var bloomThreshold: Float = 0.95
    public init() {}

    /// The look of a venue (gcb_view_look: 0-5 TRACK 1-6, 6-13 BATTLE 1-8, 14-17 STUNT 1-4, 18 OBSTACLE 1).
    public static func preset(venue: Int) -> RHLELookVenue {
        var v = RHLELookVenue()
        switch venue {
        case 2:   // TRACK 3: sunset ahead, warm; the sun's direction from the glow of its sky (16° up)
            v.sunDirection = SIMD3(0.552, 0.276, 0.787)
            v.sunColor = SIMD3(1.0, 0.62, 0.32)
            v.sunGlow = 0.8
            v.fogColor = SIMD3(0.95, 0.64, 0.50)
            v.fogDensity = 1.0 / 140000; v.fogMax = 0.10
            v.wetness = 0.55
            v.skyExpand = 2.3
            v.bloomIntensity = 0.08; v.bloomThreshold = 0.9
        case 3:   // TRACK 4: night city, neon and street lamps on a wet street; moonlight
            v.sunDirection = SIMD3(-0.3, 0.5, 0.4)
            v.sunColor = SIMD3(0.55, 0.62, 0.85)
            v.fogColor = SIMD3(0.10, 0.12, 0.22)
            v.fogDensity = 1.0 / 40000; v.fogHeightFalloff = 1.0 / 1200; v.fogMax = 0.25
            v.wetness = 1.0
            v.shadowStrength = 0.35
            v.skyExpand = 1.0; v.lightGain = 2.6; v.surfaceExpand = 1.6
            v.contrast = 1.06; v.saturation = 1.1
            v.shadowGrade = SIMD3(0.97, 1.0, 1.05); v.highlightGrade = SIMD3(1.04, 1.0, 0.95)
            v.bloomIntensity = 0.11; v.bloomThreshold = 0.8
        case 6...13:   // battle arenas: indoor and outdoor lots, dry
            v.wetness = 0.15
        case 14...18:  // stunt arenas, obstacle course: dry, night skies (a dark fog), a high light
            v.sunDirection = SIMD3(0.35, 0.8, 0.3)
            v.fogColor = SIMD3(0.08, 0.10, 0.16)
            v.wetness = 0.1
        default:
            break
        }
        return v
    }
}

public final class RHLELook {
    static let colorFormat = MTLPixelFormat.rgba16Float
    static let normalFormat = MTLPixelFormat.rgba8Unorm
    static let motionFormat = MTLPixelFormat.rgba16Float
    static let depthFormat = MTLPixelFormat.depth32Float
    static let shadowFormat = MTLPixelFormat.depth32Float
    static let outputFormat = MTLPixelFormat.rgba8Unorm
    static let shadowSize = 2048
    static let shadowHalfExtent: Float = 1600
    /// The FOV kick at full boost: clip x / y scaled by 1 - kick (about 13% wider).
    static let fovKick: Float = 0.115
    /// The interpreter's clip margin while the look is on (gcb_hle_set_view_margin): the widest kick and the shake.
    public static let viewMargin: Float = 1 / (1 - fovKick) + 0.02
    /// Motion blur: the fraction of 1/60 s the shutter is open, and the longest streak at 1440 lines.
    /// RUSH_LOOK_DEBUG=motion (dev): the output shows the motion targets instead of the picture.
    static let debugView: Int32 = ProcessInfo.processInfo.environment["RUSH_LOOK_DEBUG"] == "motion" ? 1 : 0
    static let shutter: Float = 0.45
    static let blurMaxPixels: Float = 44
    /// Motion blur by speed (the watched car's, the look's view-side input as for the shake): the shutter is `shutter` at
    /// blurSpeedMid, blurScaleTop times it from blurSpeedTop up, blurScaleStill times it standing, linear between; eased per refresh
    /// (hle_look.c blur_speed_scale).
    static let blurSpeedMid: Float = 120, blurSpeedTop: Float = 220
    static let blurScaleStill: Float = 0.6, blurScaleTop: Float = 1.4
    static let blurScaleRate: Float = 2

    public let renderer: RHLERenderer
    /// RUSH_LOOK_NO_BLUR=1 (dev): no motion blur (to compare a picture with and without it).
    public var effects: RHLELookEffects = ProcessInfo.processInfo.environment["RUSH_LOOK_NO_BLUR"] == "1" ? RHLELookEffects.all.subtracting(.motionBlur) : .all
    public private(set) var venue = RHLELookVenue()
    /// The venue (gcb_view_look); selects the venue's look.
    public var venueIndex = -1 {
        didSet { if venueIndex != oldValue { venue = RHLELookVenue.preset(venue: venueIndex) } }
    }
    /// The host's inputs at each refresh: the watched car's speed (world units per second), whether it is boosting (a boost pad,
    /// a start turbo), and the time since the last refresh.
    public var speed: Float = 0
    public var boosting = false
    public var refreshInterval: Double = 1.0 / 60
    /// How far the shown picture moved since the last refresh, in 1/60 s of game time (0: the same game frame shown again; 2: the next
    /// game frame, two fields later): TAA reprojects by the motion times this.
    public var shownFields: Float = 1
    /// RUSH_LOOK_TRACE=1 (dev): the look's inputs every 30 refreshes, and the blended draws of the car calls once.
    let trace = ProcessInfo.processInfo.environment["RUSH_LOOK_TRACE"] == "1"
    private var tracedCarDraws = false
    /// RUSH_LOOK_TIMES=1 (dev): each stage in its own command buffer, its GPU time in stageMs (slower; for the cost table).
    public var timing = ProcessInfo.processInfo.environment["RUSH_LOOK_TIMES"] == "1"
    public private(set) var stageMs: [(String, Double)] = []
    /// The tone-mapped 3D view of the last encode (encodeHUD draws it).
    public private(set) var output: MTLTexture?
    /// The scene's depth of the last encode (encodeHUD writes it with the image).
    private var sceneDepth: MTLTexture?

    var device: MTLDevice { renderer.device }
    private let queue: MTLCommandQueue
    private var kernels: [String: MTLComputePipelineState] = [:]
    private var targets: [String: MTLTexture] = [:]
    private var historyValid = false
    private var boostLevel: Float = 0
    private var lastSpeed: Float = 0
    private var boostHold: Double = 0
    /// The eased motion blur scale by speed (blurSpeedScale); 0 before the first refresh.
    private var blurScale: Float = 0
    private var frameNumber = 0
    private var sceneCache: (frame: RHLEFrame, scene: [Bool], hidden: Set<Int>, cars: Set<Int>, views: Int)?
    private var compositeState: (pipeline: MTLRenderPipelineState, depth: MTLDepthStencilState, samples: Int)?

    public init(renderer: RHLERenderer) {
        self.renderer = renderer
        queue = renderer.device.makeCommandQueue()!
    }

    /// Forget the TAA history (a cut: a new race, the look turned on).
    public func resetHistory() { historyValid = false }

    // MARK: frame analysis

    /// Which draws are the 3D view (not the HUD): the 3D draws that are not HUD icons, and anything drawn before the first of them (the
    /// clear, the backdrop). Which calls are cars (shadow casters; kept sharp by the motion blur). Which draws are the game's own car
    /// shadow (RHLELook.isGameCarShadow).
    /// `views`: how many 3D views the frame has (split screen: the views' scissors). The effects that need the camera's projection
    /// (shadows, reflections, fog, the sun) run for one view only; split screen keeps TAA, motion blur, glow and the grade.
    func analyse(_ f: RHLEFrame) -> (scene: [Bool], hidden: Set<Int>, cars: Set<Int>, views: Int) {
        if let c = sceneCache, c.frame === f { return (c.scene, c.hidden, c.cars, c.views) }
        var scissors = Set<SIMD4<Int32>>()
        var scene = [Bool](repeating: false, count: f.draws.count)
        var first3D = Int.max
        f.vertexData.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            for (i, d) in f.draws.enumerated() where d.kind == 0 && d.n > 0 && d.first + d.n <= f.vertexCount {
                var wMax = -Float.infinity
                for v in d.first..<(d.first + d.n) {
                    wMax = max(wMax, raw.baseAddress!.advanced(by: v * RHLEFrame.vertexStride + 12).assumingMemoryBound(to: Float.self).pointee)
                }
                if wMax >= RHLEWidescreenLayout.iconMaxW { scene[i] = true; first3D = min(first3D, i); scissors.insert(d.scissor) }
            }
        }
        for i in 0..<min(first3D, f.draws.count) { scene[i] = true }
        var cars = Set<Int>()
        for (ci, c) in f.calls.enumerated() where c.objectIndex >= 0 && c.objectIndex < f.objects.count {
            if RHLELook.isCar(f.objects[c.objectIndex].name) { cars.insert(ci) }
        }
        var bodies: [SIMD3<Float>] = []
        for ci in cars where f.objects[f.calls[ci].objectIndex].name.contains("FRAME") {
            let m = f.calls[ci].mv
            bodies.append(SIMD3(m.columns.3.x, m.columns.3.y, m.columns.3.z))
        }
        var hidden = Set<Int>()
        for (i, d) in f.draws.enumerated() where scene[i] && RHLELook.isGameCarShadow(d, frame: f, carBodies: bodies) { hidden.insert(i) }
        sceneCache = (f, scene, hidden, cars, scissors.count)
        return (scene, hidden, cars, scissors.count)
    }

    /// A car's own object calls: body, hood, SHEEN shell, wheels, stunt wings.
    static func isCar(_ name: String) -> Bool {
        name.hasPrefix("CAR") || name.hasPrefix("WHEEL") || name.hasPrefix("TIRE") || name.hasPrefix("WINGS")
    }

    /// The game's blob shadow under a car: one blended quad (two triangles) of no object call that does not write depth, centred
    /// under a car body (within `blobRadius` of the body call's origin).
    static let blobRadius: Float = 120
    static func isGameCarShadow(_ d: RHLEDraw, frame f: RHLEFrame, carBodies: [SIMD3<Float>]) -> Bool {
        guard d.kind == 0, d.call < 0, d.n == 6, (d.omL >> 5) & 1 == 0, d.first + d.n <= f.vertexCount else { return false }
        let blend = RHLERenderer.blendKind(omL: d.omL, cycle: Int((d.omH >> 20) & 3)).0
        guard blend == .alpha || blend == .mulDst else { return false }
        var c = SIMD3<Float>()
        f.vertexData.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            for v in d.first..<(d.first + d.n) {
                let p = raw.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                c += SIMD3(p[6], p[7], p[8]) / Float(d.n)
            }
        }
        return carBodies.contains { simd_distance($0, c) < blobRadius }
    }

    /// world -> N64 clip (before the widescreen placement), fitted by least squares to the 3D view's vertices (every 3D draw of
    /// the view shares the camera's projection).
    static func fitViewProjection(_ f: RHLEFrame, scene: [Bool], vertices: Data) -> simd_float4x4? {
        var ata = [Double](repeating: 0, count: 16)
        var atb = [[Double]](repeating: [Double](repeating: 0, count: 4), count: 4)
        var n = 0
        vertices.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            for (i, d) in f.draws.enumerated() where scene[i] && d.kind == 0 && d.n > 0 && d.first + d.n <= f.vertexCount {
                let step = max(1, d.n / 12)
                for v in stride(from: d.first, to: d.first + d.n, by: step) {
                    let p = raw.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                    let x = [Double(p[6]), Double(p[7]), Double(p[8]), 1.0]
                    let c = [Double(p[0]), Double(p[1]), Double(p[2]), Double(p[3])]
                    guard c[3] > 1 else { continue }
                    for a in 0..<4 { for b in 0..<4 { ata[a * 4 + b] += x[a] * x[b] }; for r in 0..<4 { atb[r][a] += x[a] * c[r] } }
                    n += 1
                }
            }
        }
        guard n > 16 else { return nil }
        func solve(_ A0: [Double], _ b0: [Double]) -> [Double]? {   // Gaussian elimination, 4 x 4
            var A = A0, b = b0
            for c in 0..<4 {
                var piv = c
                for r in c..<4 where abs(A[r * 4 + c]) > abs(A[piv * 4 + c]) { piv = r }
                guard abs(A[piv * 4 + c]) > 1e-12 else { return nil }
                if piv != c { for k in 0..<4 { A.swapAt(c * 4 + k, piv * 4 + k) }; b.swapAt(c, piv) }
                for r in 0..<4 where r != c {
                    let k = A[r * 4 + c] / A[c * 4 + c]
                    for j in 0..<4 { A[r * 4 + j] -= k * A[c * 4 + j] }
                    b[r] -= k * b[c]
                }
            }
            return (0..<4).map { b[$0] / A[$0 * 4 + $0] }
        }
        var rows: [SIMD4<Float>] = []
        for r in 0..<4 {
            guard let m = solve(ata, atb[r]) else { return nil }
            rows.append(SIMD4(Float(m[0]), Float(m[1]), Float(m[2]), Float(m[3])))
        }
        return simd_float4x4(rows: rows)
    }

    /// Orthographic world -> clip from the sun around `centre`, snapped to whole shadow-map texels along the map's axes (a moving
    /// centre does not make the shadow's edge crawl).
    static func sunViewProjection(sun: SIMD3<Float>, centre: SIMD3<Float>) -> simd_float4x4 {
        let f = -simd_normalize(sun)
        var r = simd_cross(f, SIMD3<Float>(0, 1, 0))
        if simd_length(r) < 1e-4 { r = simd_cross(f, SIMD3(1, 0, 0)) }
        r = simd_normalize(r)
        let u = simd_cross(r, f)
        let e = shadowHalfExtent, depth: Float = 20000
        let texel = 2 * e / Float(shadowSize)
        let cr = (simd_dot(r, centre) / texel).rounded() * texel, cu = (simd_dot(u, centre) / texel).rounded() * texel
        let rows = [SIMD4(r / e, -cr / e),
                    SIMD4(u / e, -cu / e),
                    SIMD4(f / (2 * depth), -simd_dot(f, centre) / (2 * depth) + 0.5),
                    SIMD4<Float>(0, 0, 0, 1)]
        return simd_float4x4(rows: rows)
    }

    static func halton(_ i: Int, _ b: Int) -> Float {
        var f: Float = 1, r: Float = 0, k = i
        while k > 0 { f /= Float(b); r += f * Float(k % b); k /= b }
        return r
    }

    static func linear(_ c: SIMD3<Float>) -> SIMD3<Float> { SIMD3(powf(c.x, 2.2), powf(c.y, 2.2), powf(c.z, 2.2)) }

    /// Each call's mean screen motion over 1/60 s (N64 clip, then the scene's x placement): GLB substitutes and smoothed bodies
    /// draw their own vertices, which have no previous positions.
    static func callMotion(_ f: RHLEFrame, vertices: Data, previous: Data, xScale: Float) -> [Int: SIMD2<Float>] {
        var out: [Int: SIMD2<Float>] = [:]
        vertices.withUnsafeBytes { (cur: UnsafeRawBufferPointer) in
            previous.withUnsafeBytes { (prev: UnsafeRawBufferPointer) in
                for (ci, c) in f.calls.enumerated() where c.drawCount > 0 {
                    var sum = SIMD2<Float>(), n = 0
                    for di in c.firstDraw..<min(c.firstDraw + c.drawCount, f.draws.count) {
                        let d = f.draws[di]
                        guard d.kind == 0, d.first + d.n <= f.vertexCount else { continue }
                        for v in stride(from: d.first, to: d.first + d.n, by: max(1, d.n / 8)) {
                            let a = cur.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                            let b = prev.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                            guard a[3] > 1e-3, b[3] > 1e-3 else { continue }
                            sum += SIMD2(a[0] / a[3] - b[0] / b[3], a[1] / a[3] - b[1] / b[3]); n += 1
                        }
                    }
                    if n > 0 { out[ci] = sum / Float(n) * SIMD2(xScale, 1) }
                }
            }
        }
        return out
    }

    // MARK: resources

    func kernel(_ name: String) -> MTLComputePipelineState {
        if let k = kernels[name] { return k }
        let k = try! device.makeComputePipelineState(function: renderer.library.makeFunction(name: name)!)
        kernels[name] = k
        return k
    }

    func target(_ name: String, _ format: MTLPixelFormat, _ w: Int, _ h: Int, renderTarget: Bool = false) -> MTLTexture {
        if let t = targets[name], t.width == w, t.height == h { return t }
        let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: format, width: max(1, w), height: max(1, h), mipmapped: false)
        d.usage = format == .depth32Float ? [.renderTarget, .shaderRead] : (renderTarget ? [.renderTarget, .shaderRead] : [.shaderRead, .shaderWrite])
        d.storageMode = .private
        let t = device.makeTexture(descriptor: d)!
        targets[name] = t
        if name.hasPrefix("history") { historyValid = false }
        return t
    }

    lazy var linearSampler: MTLSamplerState = {
        let d = MTLSamplerDescriptor()
        d.minFilter = .linear; d.magFilter = .linear; d.mipFilter = .linear
        d.sAddressMode = .clampToEdge; d.tAddressMode = .clampToEdge; d.rAddressMode = .clampToEdge
        return device.makeSamplerState(descriptor: d)!
    }()
    lazy var shadowSampler: MTLSamplerState = {
        let d = MTLSamplerDescriptor()
        d.minFilter = .linear; d.magFilter = .linear
        d.sAddressMode = .clampToEdge; d.tAddressMode = .clampToEdge
        d.compareFunction = .lessEqual
        return device.makeSamplerState(descriptor: d)!
    }()

    // MARK: uniforms (RHLELookShaders RHLELookU)

    struct Uniforms {
        var vp = matrix_identity_float4x4
        var invVp = matrix_identity_float4x4
        var lightVp = matrix_identity_float4x4
        var size = SIMD4<Float>()
        var sunDir = SIMD4<Float>()
        var sunScreen = SIMD4<Float>()
        var sunColor = SIMD4<Float>()
        var fogA = SIMD4<Float>()
        var fogColor = SIMD4<Float>()
        var shadowP = SIMD4<Float>()
        var shadowTint = SIMD4<Float>()
        var ssrP = SIMD4<Float>()
        var hdrP = SIMD4<Float>()
        var bloomP = SIMD4<Float>()
        var gradeP = SIMD4<Float>()
        var gradeShadow = SIMD4<Float>()
        var gradeHigh = SIMD4<Float>()
        var taaP = SIMD4<Float>()
        var mbP = SIMD4<Float>()
        var flags = SIMD4<Int32>()
        var misc = SIMD4<Float>()
    }
    static let shadowsBit: Int32 = 1, reflectionsBit: Int32 = 2, fogBit: Int32 = 4, taaBit: Int32 = 8, motionBit: Int32 = 16, bloomBit: Int32 = 32

    /// The view kick of this refresh: the FOV kick (boost) and the camera shake (speed), as clip x / y scale and offset.
    func viewKick() -> SIMD4<Float> {
        // boost: a pad or a hard launch (the speed rising faster than about 0.9 g) holds it 0.6 s; in fast, out slowly
        let dt = Float(min(max(refreshInterval, 1.0 / 240), 0.1))
        let accel = (speed - lastSpeed) / dt
        lastSpeed = speed
        if boosting || accel > 80 { boostHold = 0.6 }
        boostHold = max(0, boostHold - Double(dt))
        let target: Float = boostHold > 0 ? 1 : 0
        boostLevel += (target - boostLevel) * min(1, dt * (target > boostLevel ? 8 : 2.5))
        var kick = SIMD4<Float>(1, 1, 0, 0)
        if effects.contains(.fovKick) { let k = 1 - RHLELook.fovKick * boostLevel; kick.x = k; kick.y = k }
        if effects.contains(.shake) {
            let t = Float(frameNumber) * dt * 60
            let a = 0.0014 * min(1, speed / 250) * (0.6 + 0.8 * boostLevel)
            kick.z = a * (sin(t * 1.7) * 0.6 + sin(t * 3.1 + 1.3) * 0.4)
            kick.w = a * (sin(t * 2.3 + 0.4) * 0.6 + sin(t * 4.3 + 2.1) * 0.4)
        }
        return kick
    }

    /// The motion blur's shutter scale by speed this refresh, eased from the last refresh's.
    func blurSpeedScale() -> Float {
        let dt = Float(min(max(refreshInterval, 1.0 / 240), 0.1))
        let s = max(0, speed)
        let target: Float
        if s < RHLELook.blurSpeedMid {
            target = RHLELook.blurScaleStill + (1 - RHLELook.blurScaleStill) * s / RHLELook.blurSpeedMid
        } else if s < RHLELook.blurSpeedTop {
            target = 1 + (RHLELook.blurScaleTop - 1) * (s - RHLELook.blurSpeedMid) / (RHLELook.blurSpeedTop - RHLELook.blurSpeedMid)
        } else {
            target = RHLELook.blurScaleTop
        }
        blurScale = blurScale <= 0 ? target : blurScale + (target - blurScale) * min(1, dt * RHLELook.blurScaleRate)
        return blurScale
    }

    // MARK: encode

    /// Draw the frame's 3D view with the look into `output` (the shadow map, the scene, the post-processing), in `cb`. `vertices`:
    /// this refresh's vertex records (the draw-time interpolation) or nil; `previous`: the same records 1/60 s earlier (positions
    /// only differ), or nil (no motion). False: nothing drawn (no 3D view in the frame); the caller draws the frame without the look.
    public func encode(_ frame: RHLEFrame, vertices: Data?, previous: Data?, commandBuffer cb: MTLCommandBuffer, width W: Int, height H: Int) -> Bool {
        let r = renderer
        let verts = (vertices?.count == frame.vertexData.count) ? vertices! : frame.vertexData
        let (scene, hiddenShadows, cars, views) = analyse(frame)
        let oneView = views <= 1
        let hidden = oneView ? hiddenShadows : []
        guard let n64VP = RHLELook.fitViewProjection(frame, scene: scene, vertices: verts) else { return false }
        r.precompileLook()
        frameNumber += 1
        stageMs = []
        let fx = effects
        let kick = viewKick()
        let blur = blurSpeedScale()
        if trace && frameNumber % 30 == 0 {
            FileHandle.standardError.write(Data(String(format: "[look] venue %d speed %.1f boost pad %d level %.2f shown fields %.1f interval %.4f kick %.3f blur %.2f\n",
                                                       venueIndex, speed, boosting ? 1 : 0, boostLevel, shownFields, refreshInterval, kick.x, blur).utf8))
        }
        if trace && !tracedCarDraws {
            tracedCarDraws = true
            for (i, d) in frame.draws.enumerated() where d.call >= 0 && cars.contains(d.call) && scene[i] {
                let bk = RHLERenderer.blendKind(omL: d.omL, cycle: Int((d.omH >> 20) & 3)).0
                guard bk != .opaque || (d.omL >> 5) & 1 == 0 else { continue }
                let name = frame.objects[frame.calls[d.call].objectIndex].name
                let key = d.tex.first.flatMap { $0 >= 0 ? frame.textures[$0].keyHex : nil } ?? "-"
                FileHandle.standardError.write(Data("[look] car draw \(i) \(name) blend \(bk) zupd \((d.omL >> 5) & 1) zcmp \((d.omL >> 4) & 1) decal \((d.omL >> 10) & 3 == 3) n \(d.n) tex \(key)\n".utf8))
            }
            let centre = renderer.environmentScene(frame)?.centre ?? .zero
            verts.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
                for (i, d) in frame.draws.enumerated() where scene[i] && d.call < 0 && d.kind == 0 && d.n > 0 {
                    let bk = RHLERenderer.blendKind(omL: d.omL, cycle: Int((d.omH >> 20) & 3)).0
                    guard bk != .opaque else { continue }
                    var c = SIMD3<Float>()
                    for v in d.first..<(d.first + d.n) {
                        let p = raw.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                        c += SIMD3(p[6], p[7], p[8])
                    }
                    c /= Float(d.n)
                    let key = d.tex.first.flatMap { $0 >= 0 ? frame.textures[$0].keyHex : nil } ?? "-"
                    FileHandle.standardError.write(Data(String(format: "[look] loose draw %d blend %@ zupd %d n %d tex %@ dist to player car %.0f\n", i, "\(bk)", Int((d.omL >> 5) & 1), d.n, key, simd_distance(c, centre)).utf8))
                }
            }
        }
        var jitter = SIMD2<Float>(0, 0)
        if fx.contains(.taa) {
            let i = frameNumber % 8 + 1
            jitter = SIMD2(RHLELook.halton(i, 2) - 0.5, RHLELook.halton(i, 3) - 0.5) * SIMD2(2 / Float(W), -2 / Float(H))
        }
        let prev = (previous?.count == verts.count) ? previous : nil
        let xScale = (r.firstScenePlacement?.scale ?? (4.0 / 3.0) / r.config.aspect) * kick.x
        r.callMotion = prev.map { RHLELook.callMotion(frame, vertices: verts, previous: $0, xScale: xScale) } ?? [:]
        r.previousVertices = prev
        r.carCalls = cars
        r.lookHidden = fx.contains(.shadows) ? hidden : []
        r.lookLightGain = venue.lightGain
        r.forest.sunDirection = venue.sunDirection; r.forest.sunColor = venue.sunColor

        func run(_ name: String, _ body: (MTLCommandBuffer) -> Void) {
            if !timing { body(cb); return }
            guard let own = queue.makeCommandBuffer() else { return }
            body(own)
            own.commit(); own.waitUntilCompleted()
            stageMs.append((name, (own.gpuEndTime - own.gpuStartTime) * 1000))
        }
        defer {   // the app's own pass (the HUD) draws as without the look
            r.pass = .normal; r.drawFilter = nil; r.view = RHLEViewU(); r.previousVertices = nil; r.callMotion = [:]; r.lookHidden = []
        }

        // the shadow map: the cars from the sun, around the player's car
        let sun = simd_normalize(venue.sunDirection)
        let envScene = r.environmentScene(frame)
        let lightVP = RHLELook.sunViewProjection(sun: sun, centre: envScene?.centre ?? .zero)
        let shadowMap = target("shadow", RHLELook.shadowFormat, RHLELook.shadowSize, RHLELook.shadowSize)
        let shadows = fx.contains(.shadows) && envScene != nil && oneView
        if shadows {
            run("shadow map") { cb in
                let rp = MTLRenderPassDescriptor()
                rp.depthAttachment.texture = shadowMap
                rp.depthAttachment.loadAction = .clear; rp.depthAttachment.clearDepth = 1; rp.depthAttachment.storeAction = .store
                guard let enc = cb.makeRenderCommandEncoder(descriptor: rp) else { return }
                enc.label = "look: shadow map"
                r.pass = .lookShadow
                r.view = RHLEViewU(light: lightVP)
                // the cars, and the volumetric trees (RHLEForest) when they are drawn
                let trees = r.config.highQuality && r.config.trees3D
                r.drawFilter = { i in
                    scene[i] && (frame.draws[i].call >= 0 && cars.contains(frame.draws[i].call)
                                 || trees && RHLEForestCatalog.kind(of: frame.draws[i], frame: frame) != nil)
                }
                r.encode(frame, into: enc, width: RHLELook.shadowSize, height: RHLELook.shadowSize, vertices: vertices)
                enc.endEncoding()
            }
        }

        // the scene: HDR colour, normal, motion + material, depth
        let color = target("color", RHLELook.colorFormat, W, H, renderTarget: true)
        let normals = target("normal", RHLELook.normalFormat, W, H, renderTarget: true)
        let motion = target("motion", RHLELook.motionFormat, W, H, renderTarget: true)
        let depth = target("depth", RHLELook.depthFormat, W, H)
        sceneDepth = depth
        run("scene") { cb in
            let rp = MTLRenderPassDescriptor()
            for (k, t) in [color, normals, motion].enumerated() {
                rp.colorAttachments[k].texture = t
                rp.colorAttachments[k].loadAction = .clear
                rp.colorAttachments[k].clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: k == 0 ? 1 : 0)
                rp.colorAttachments[k].storeAction = .store
            }
            rp.depthAttachment.texture = depth
            rp.depthAttachment.loadAction = .clear; rp.depthAttachment.clearDepth = 1; rp.depthAttachment.storeAction = .store
            guard let enc = cb.makeRenderCommandEncoder(descriptor: rp) else { return }
            enc.label = "look: scene"
            r.pass = .lookScene
            r.view = RHLEViewU(kick: kick, jitter: SIMD4(jitter.x, jitter.y, 0, 0))
            r.drawFilter = { scene[$0] }
            r.encode(frame, into: enc, width: W, height: H, vertices: vertices)
            enc.endEncoding()
        }

        // the screen projection of the scene: N64 clip -> widescreen placement -> kick (no jitter)
        let place = r.firstScenePlacement ?? ((4.0 / 3.0) / r.config.aspect, 0)
        let P = simd_float4x4(rows: [SIMD4(place.scale, 0, 0, place.offset), SIMD4(0, 1, 0, 0), SIMD4(0, 0, 1, 0), SIMD4(0, 0, 0, 1)])
        let K = simd_float4x4(rows: [SIMD4(kick.x, 0, 0, kick.z), SIMD4(0, kick.y, 0, kick.w), SIMD4(0, 0, 1, 0), SIMD4(0, 0, 0, 1)])
        let vp = K * P * n64VP
        var u = Uniforms()
        u.vp = vp; u.invVp = vp.inverse; u.lightVp = lightVP
        u.size = SIMD4(Float(W), Float(H), 1 / Float(W), 1 / Float(H))
        u.sunDir = SIMD4(sun, 0)
        let sc = vp * SIMD4(sun, 0)
        if sc.w > 0 {
            let uv = SIMD2((sc.x / sc.w) * 0.5 + 0.5, 0.5 - (sc.y / sc.w) * 0.5)
            let off = max(0, max(abs(uv.x - 0.5), abs(uv.y - 0.5)) - 0.5)
            u.sunScreen = SIMD4(uv.x, uv.y, 1, max(0, 1 - off * 2.5))
        }
        u.sunColor = SIMD4(RHLELook.linear(venue.sunColor), venue.sunGlow)
        u.fogA = SIMD4(venue.fogDensity, venue.fogHeightFalloff, 0, venue.fogMax)
        u.fogColor = SIMD4(RHLELook.linear(venue.fogColor), 0)
        u.shadowP = SIMD4(venue.shadowStrength, 6, 0.75 / Float(RHLELook.shadowSize), 0)
        u.shadowTint = SIMD4(venue.shadowTint, 0)
        u.ssrP = SIMD4(0.75, 0.06, 9000, venue.wetness)
        u.hdrP = SIMD4(venue.skyExpand, 0, venue.surfaceExpand, 0)
        u.bloomP = SIMD4(venue.bloomThreshold, 0.5, venue.bloomIntensity, 0)
        u.gradeP = SIMD4(venue.exposure, venue.contrast, venue.saturation, fx.contains(.taa) ? 0.2 : 0)
        u.gradeShadow = SIMD4(venue.shadowGrade, 0); u.gradeHigh = SIMD4(venue.highlightGrade, 0)
        u.taaP = SIMD4(0.9, shownFields, historyValid ? 1 : 0, 0)
        u.mbP = SIMD4(RHLELook.shutter * blur, RHLELook.blurMaxPixels * max(1, blur) * Float(H) / 1440, 0, 0)
        var flags: Int32 = 0
        if shadows { flags |= RHLELook.shadowsBit }
        if fx.contains(.reflections) && venue.wetness > 0 && oneView { flags |= RHLELook.reflectionsBit }
        if fx.contains(.fog) && oneView { flags |= RHLELook.fogBit }
        if !oneView { u.sunColor.w = 0 }
        if fx.contains(.bloom) { flags |= RHLELook.bloomBit }
        u.flags = SIMD4(flags, RHLELook.debugView, 0, 0)
        u.misc = SIMD4(Float(frameNumber), 0, 0, 0)

        func dispatch(_ enc: MTLComputeCommandEncoder, _ name: String, _ w: Int, _ h: Int, _ tex: [MTLTexture?], _ uu: Uniforms) {
            enc.setComputePipelineState(kernel(name))
            for (i, t) in tex.enumerated() { enc.setTexture(t, index: i) }
            var v = uu
            enc.setBytes(&v, length: MemoryLayout<Uniforms>.stride, index: 0)
            enc.setSamplerState(linearSampler, index: 0)
            enc.setSamplerState(shadowSampler, index: 1)
            enc.dispatchThreads(MTLSize(width: w, height: h, depth: 1), threadsPerThreadgroup: MTLSize(width: 8, height: 8, depth: 1))
        }
        func compute(_ name: String, _ body: (MTLComputeCommandEncoder) -> Void) {
            run(name) { cb in
                guard let enc = cb.makeComputeCommandEncoder() else { return }
                enc.label = "look: \(name)"
                body(enc)
                enc.endEncoding()
            }
        }
        let W2 = (W + 1) / 2, H2 = (H + 1) / 2
        let refl = target("refl", .rgba16Float, W2, H2), reflB = target("reflB", .rgba16Float, W2, H2)
        if flags & RHLELook.reflectionsBit != 0 {
            compute("reflections") { enc in
                dispatch(enc, "look_ssr", W2, H2, [color, depth, normals, motion, refl, r.environment?.cube ?? r.blackCube], u)
                var ux = u; ux.misc = SIMD4(u.misc.x, 1, 0, 0)
                dispatch(enc, "look_blur", W2, H2, [refl, reflB], ux)
                ux.misc = SIMD4(u.misc.x, 0, 1, 0)
                dispatch(enc, "look_blur", W2, H2, [reflB, refl], ux)
            }
        }
        let hdrA = target("hdrA", .rgba16Float, W, H), hdrB = target("hdrB", .rgba16Float, W, H)
        compute("light") { enc in dispatch(enc, "look_light", W, H, [color, depth, normals, motion, shadowMap, refl, hdrA], u) }
        var cur = hdrA
        if fx.contains(.taa) {
            let read = target(frameNumber % 2 == 0 ? "historyA" : "historyB", .rgba16Float, W, H)
            let write = target(frameNumber % 2 == 0 ? "historyB" : "historyA", .rgba16Float, W, H)
            var ut = u; ut.taaP.z = historyValid ? 1 : 0
            compute("TAA") { enc in dispatch(enc, "look_taa", W, H, [hdrA, read, motion, depth, write], ut) }
            historyValid = true
            cur = write
        } else { historyValid = false }
        if fx.contains(.motionBlur) && prev != nil {
            let out = cur === hdrA ? hdrB : hdrA
            compute("motion blur") { enc in dispatch(enc, "look_motion_blur", W, H, [cur, motion, out], u) }
            cur = out
        }
        var bloom: MTLTexture? = nil
        if fx.contains(.bloom) {
            var levels: [MTLTexture] = [], ups: [MTLTexture] = []
            var w = W2, h = H2
            for l in 0..<5 {
                levels.append(target("bloom\(l)", .rgba16Float, w, h)); ups.append(target("bloomUp\(l)", .rgba16Float, w, h))
                w = max(1, w / 2); h = max(1, h / 2)
            }
            compute("bloom") { enc in
                dispatch(enc, "look_bloom_prefilter", levels[0].width, levels[0].height, [cur, levels[0]], u)
                for l in 1..<5 { dispatch(enc, "look_bloom_down", levels[l].width, levels[l].height, [levels[l - 1], levels[l]], u) }
                dispatch(enc, "look_bloom_up", levels[3].width, levels[3].height, [levels[4], levels[3], ups[3]], u)
                for l in stride(from: 2, through: 0, by: -1) {
                    dispatch(enc, "look_bloom_up", levels[l].width, levels[l].height, [ups[l + 1], levels[l], ups[l]], u)
                }
            }
            bloom = ups[0]
        }
        let final = target("output", RHLELook.outputFormat, W, H)
        compute("tone map") { enc in dispatch(enc, "look_tonemap", W, H, [cur, bloom ?? cur, final, motion], u) }
        output = final
        if timing && frameNumber % 30 == 0 {
            FileHandle.standardError.write(Data(("[look] stage ms:" + stageMs.map { String(format: " %@ %.3f", $0.0, $0.1) }.joined() + "\n").utf8))
            if r.config.highQuality && r.config.trees3D {
                let c = r.forest.lastCost
                FileHandle.standardError.write(Data(String(format: "[look] trees: prepare %.3f ms CPU, %d instances, %d triangles\n", c.cpuMs, c.instances, c.triangles).utf8))
            }
        }
        return true
    }

    /// In the app's pass (colour and depth in the renderer's formats and sample count): the tone-mapped 3D view of the last encode,
    /// then every draw of the frame that is not the 3D view, as the game draws them.
    public func encodeHUD(_ frame: RHLEFrame, vertices: Data?, into enc: MTLRenderCommandEncoder, width: Int, height: Int) {
        let r = renderer
        guard let img = output, let depth = sceneDepth, let cs = composite() else { return }
        enc.setRenderPipelineState(cs.pipeline)
        enc.setDepthStencilState(cs.depth)
        enc.setScissorRect(MTLScissorRect(x: 0, y: 0, width: width, height: height))
        enc.setFragmentTexture(img, index: 0)
        enc.setFragmentTexture(depth, index: 1)
        enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        let (scene, _, _, _) = analyse(frame)
        r.drawFilter = { !scene[$0] }
        r.encode(frame, into: enc, width: width, height: height, vertices: vertices)
        r.drawFilter = nil
    }

    func composite() -> (pipeline: MTLRenderPipelineState, depth: MTLDepthStencilState, samples: Int)? {
        if let c = compositeState, c.samples == renderer.sampleCount { return c }
        let d = MTLRenderPipelineDescriptor()
        d.vertexFunction = renderer.library.makeFunction(name: "rhle_vs_fullscreen")
        d.fragmentFunction = renderer.library.makeFunction(name: "rhle_fs_look_image")
        d.colorAttachments[0].pixelFormat = renderer.colorFormat
        d.depthAttachmentPixelFormat = renderer.depthFormat
        d.rasterSampleCount = renderer.sampleCount
        let sd = MTLDepthStencilDescriptor()
        sd.depthCompareFunction = .always
        sd.isDepthWriteEnabled = true   /* the scene's depth, for the HUD draws that compare depth */
        guard let p = try? device.makeRenderPipelineState(descriptor: d), let ds = device.makeDepthStencilState(descriptor: sd) else { return nil }
        compositeState = (p, ds, renderer.sampleCount)
        return compositeState
    }
}
