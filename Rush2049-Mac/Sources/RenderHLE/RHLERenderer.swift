// RenderHLE — Metal renderer for the normalized draw list.
//
// App API:
//   let r = RHLERenderer(device: dev, colorFormat: .bgra8Unorm, depthFormat: .depth32Float,
//                        resources: resourcesFolderURL)!          // precompiles every census pipeline
//   r.config.aspect = Float(view.bounds.width / view.bounds.height)
//   per frame:  let frame = try RHLEFrame(packed: blob)            // rdl_pack_frame()
//               r.encode(frame, into: encoder, width: w, height: h) // inside the app's render pass
//   offscreen:  r.render(frame, width: 640, height: 476) -> RGBA8 bytes
//
// What it does per draw: combiner key -> generated fragment function (uber
// fallback), render mode -> blend/depth state, tiles -> key-indexed texture
// cache (resources folder replacements at any resolution), object calls ->
// GLB substitutes from the resources folder (same MV/P/viewport), widescreen
// (3D widened, 2D centred 4:3), hi-res (framebuffer-normalized positions,
// N64 mip selection at native resolution).

import Foundation
import Metal
import simd

struct RHLEDrawU {
    var c0 = SIMD4<Int32>(), c1 = SIMD4<Int32>(), a0 = SIMD4<Int32>(), a1 = SIMD4<Int32>()
    var prim = SIMD4<Float>(), env = SIMD4<Float>(), fogc = SIMD4<Float>(), blendc = SIMD4<Float>(), fill = SIMD4<Float>()
    var tile: (SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>) =
        (.zero, .zero, .zero, .zero, .zero, .zero, .zero, .zero)
    var tsize: (SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>, SIMD4<Float>) =
        (.zero, .zero, .zero, .zero, .zero, .zero, .zero, .zero)
    var mode = SIMD4<Int32>(), bl0 = SIMD4<Int32>(), bl1 = SIMD4<Int32>(), lod = SIMD4<Int32>()
    var misc = SIMD4<Float>()
    var fogp = SIMD4<Float>()     // per-pixel fog (high quality): on, mul, ofs
    var refl = SIMD4<Float>()     // car paint reflection (high quality, RHLEReflections): mode, strength, F0, environment mip level
    var eye = SIMD4<Float>()      // the camera's world position
    var camRight = SIMD4<Float>(), camUp = SIMD4<Float>(), camFwd = SIMD4<Float>()   // its axes; .w: the SHEEN texgen scales
    var look = SIMD4<Float>()     // the look's scene pass (RHLELook): colour gain, material, writes the normal / motion targets
    var nearFade = SIMD4<Float>() // x: a smoke puff's near fade (RHLERenderer.smokeNearFade; the combined alpha times x), 0 = none
}

/// The view transform of the draw-list and GLB vertex shaders after the widescreen placement (buffer 2; RHLEShaders RHLEViewU).
/// Without the look it is the identity and buffer 3 is the vertex buffer itself.
struct RHLEViewU {
    var kick = SIMD4<Float>(1, 1, 0, 0)      // clip x / y scale and offset (NDC, times w): FOV kick, camera shake
    var jitter = SIMD4<Float>()              // TAA sub-pixel offset (NDC)
    var motion = SIMD4<Float>()              // xy: a GLB / smoothed call's screen motion over 1/60 s (NDC); z = 1: buffer 3 has the
                                             // draw-list vertices' positions 1/60 s earlier
    var light = matrix_identity_float4x4     // world -> the sun's clip space (the shadow pass)
}

/// What an encode draws into: the app's pass (`normal`), the look's scene pass (HDR colour, normal, motion and material targets,
/// single sample), or the look's shadow map (depth only, the sun's view).
enum RHLEPass { case normal, lookScene, lookShadow }

struct RHLEGlbU {
    var mvpf = matrix_identity_float4x4
    var mv = matrix_identity_float4x4
    var factor = SIMD4<Float>(1, 1, 1, 1)
    var lightCol: (SIMD4<Float>, SIMD4<Float>, SIMD4<Float>) = (.zero, .zero, .zero)
    var lightDir: (SIMD4<Float>, SIMD4<Float>, SIMD4<Float>) = (.zero, .zero, .zero)
    var flags = SIMD4<Int32>()
    var fog = SIMD4<Float>()
    var normals = SIMD4<Int32>()  // x: the model has normals (world normal out for reflections)
}

public struct RHLERenderStats {
    public var drawsSubmitted = 0
    public var drawsSkipped = 0       // depth-buffer clears drawn into the z image, empty draws
    public var triangles = 0
    public var generatedDraws = 0     // drawn with a generated combiner function
    public var uberDraws = 0          // drawn with the uber fallback
    public var uberKeys: Set<String> = []
    public var unmodelled = 0         // draws using RDP features not modelled (detail/sharpen LOD)
    public var objectsHidden = 0
    public var callsSubstituted = 0   // object calls drawn from a GLB
    public var trianglesSmoothed = 0  // game triangles drawn as rounded patches (RHLEBodySmoothing)
    public var smoothMs = 0.0         // CPU time tessellating them
    public var texturesBound = 0
    public var texturesSubstituted = 0
    public var pipelines = 0
}

public struct RHLEConfig {
    /// Output aspect (width/height); 4/3 = original. Wider values widen the
    /// 3D view (pair with RdlParams.clip_x_scale / rdl_set_host_view so the
    /// geometry outside 4:3 is not culled) and keep 2D rects 4:3 centred.
    public var aspect: Float = 4.0 / 3.0
    /// Draws attributed to these object names are not drawn.
    public var hiddenObjects: Set<String> = []
    /// Draw models/<OBJ>_LOD<n>.glb / <OBJ>.glb instead of the game's geometry.
    public var substituteModels = true
    /// Validation: false forces the uber combiner for every draw.
    public var useGenerated = true
    /// High quality (NOT the N64's look; off = today's output exactly): every texture with a mip chain (RHLETextureCache.highQuality),
    /// trilinear + 16x anisotropic filtering on 3D surfaces, replacement mip keys sharing one chain, explicit pixel-centre gradients,
    /// and alpha-to-coverage for alpha-tested cut-outs when the target is multisampled (sampleCount > 1). The app pairs it with 4x MSAA.
    public var highQuality = false
    /// Host-only level-of-detail bias for GLB-substituted objects: a call the game drew at level n is drawn with the
    /// substitute of level max(0, n - bias) when there is one. 0 here: this repo scales the game's own switch distances
    /// in the view pass (gcb_set_view_detail); a build that cannot change the game code can set 1 with high quality.
    public var modelLodBias = 0
    /// High quality only: round the allowlisted N64 car bodies (RHLEBodySmoothing) the game draws with its own model.
    public var smoothBodies = true
    /// Widescreen race layout (high quality; the host sets it in the race states): HUD elements anchored to the screen /
    /// view edges, split-screen views sharing the extra width (RHLEWidescreenLayout). Off: 2D stays the centred 4:3 picture.
    public var raceLayout = false
    /// Per-pixel fog with high quality (RHLEPixelFog); false keeps the RSP's per-vertex fog (comparison frames).
    public var pixelFog = true
    /// Car paint reflections with high quality (RHLEReflections; the host renders the environment with updateEnvironment).
    public var reflections = true
    /// The sky drawn round with high quality (RHLESkyDome); false keeps the game's flat panels (comparison frames).
    public var roundSky = true
    /// With the round sky, each clamped panel from a padded texture that continues across its edges (RHLESkySeams).
    public var skySeams = true
    /// Volumetric trees and forest walls with high quality (RHLEForest); false keeps the game's crossed cards and flat strips.
    public var trees3D = true
    /// High quality on a target wider than 4:3, outside the race layout: how the sides of a front-end screen with a full-screen
    /// background are filled from it, blurred and darkened (RHLEBackdrop; the host turns it on in the front end). false: left clear.
    public var backdrop = false
    public init() {}
}

public final class RHLERenderer {
    public let device: MTLDevice
    let queue: MTLCommandQueue
    let library: MTLLibrary
    public let colorFormat: MTLPixelFormat
    public let depthFormat: MTLPixelFormat
    /// Samples per pixel of the target the encoder draws into (1, or 4 with high quality). Changing it rebuilds the pipelines.
    public var sampleCount: Int {
        didSet {
            guard sampleCount != oldValue else { return }
            pipelines.removeAll()
            _ = precompile()
        }
    }
    /// The largest anisotropy the high-quality samplers use (Metal: 1...16).
    public static let maxAnisotropy = 16
    var pipelines: [String: MTLRenderPipelineState] = [:]
    var depthStates: [String: MTLDepthStencilState] = [:]
    var samplers: [String: MTLSamplerState] = [:]
    public var stats = RHLERenderStats()
    public var config = RHLEConfig()
    public let textures: RHLETextureCache
    public let models: RHLEModelLibrary
    /// Rounded N64 car bodies (high quality): data from Resources/models/body_smoothing.json, reloaded with the resources or pack.
    public private(set) var bodySmoothing: RHLEBodySmoothing
    var smoothRing: [MTLBuffer] = []
    var smoothRingIndex = 0
    var smoothIndices: MTLBuffer?
    var smoothIndexTriangles = 0
    var smoothVertices: [UInt8] = []
    var ring: [MTLBuffer] = []
    var ringIndex = 0
    /// Vertex buffers in the ring: 3 frames in flight, two encodes each (a front-end frame's background, RHLEBackdrop, then the frame).
    static let vertexRingSize = 6
    /// The front end's background on a wider target (high quality, config.backdrop).
    let backdrop = RHLEBackdrop()
    /// The N64 paint colour index of an RGBA5551 colour (the host's game state: paint_colors_rgba5551), nil = none; selects
    /// models/<OBJ>_LOD<n>@paint<k>.glb by a call's paint colour.
    public var paintIndex: ((UInt16) -> Int?)?
    let traceModels = ProcessInfo.processInfo.environment["RUSH_HLE_TRACE"] == "models"
    var modelTraceFrames = 0
    /// RUSH_TEXAREA=<path>: screen area per texture key (RHLETextureArea)
    let textureArea = RHLETextureArea()
    let dummy: MTLTexture
    /// Car paint reflections: the environment cube map (made on first use) and the scene of the last frame (RHLEEnvironmentScene).
    public private(set) var environment: RHLEEnvironmentMap?
    private var sceneCache: (frame: RHLEFrame, scene: RHLEEnvironmentScene?)?
    var reflecting: Bool { config.highQuality && config.reflections }
    func environmentScene(_ frame: RHLEFrame) -> RHLEEnvironmentScene? {
        if let c = sceneCache, c.frame === frame { return c.scene }
        let s = RHLEEnvironmentScene(frame: frame)
        sceneCache = (frame, s)
        return s
    }
    /// The round sky's axis in the sky model's space (RHLESkyDome), kept across frames.
    let skyAxis = RHLESkyAxis()
    /// The volumetric trees (high quality, config.trees3D): species meshes, wall joins, the frame's instances.
    private(set) lazy var forest: RHLEForest = {
        let f = RHLEForest(device: device)
        f.replacement = { [unowned self] key in self.textures.replacementFile(key) }
        f.modelFolder = treeModelFolder
        return f
    }()
    /// The forest of the last encode (nil: none drawn), for the cost table.
    private(set) var lastForest: RHLEForestFrame?
    /// Per-pixel fog parameters of the last frame encoded (high quality; RHLEPixelFog), kept while the frame stays.
    private var fogCache: (frame: RHLEFrame, fog: RHLEPixelFog)?
    /// The widescreen race layout of the last frame encoded (RHLEWidescreenLayout), kept while the frame and target size stay.
    private var layoutCache: (frame: RHLEFrame, width: Int, height: Int, layout: RHLEWidescreenLayout?)?
    /// The widest view of the last race layout relative to its 4:3 width (1 = none): the host widens the interpreter's x clip to match.
    public private(set) var layoutViewWidening: Float = 1

    // The look (RHLELook): the pass being encoded, which draws it encodes (nil: all), the vertex shaders' view transform, the
    // positions 1/60 s earlier of the draw-list vertices (buffer 3) and the screen motion of each GLB / smoothed call, the car calls
    // (material and shadow casters), the draws left out (the game's own car shadows while the look draws real ones) and the gain of
    // the game's additive light. Defaults: the app's normal pass, nothing changed.
    var pass = RHLEPass.normal
    var drawFilter: ((Int) -> Bool)? = nil
    var view = RHLEViewU()
    var previousVertices: Data? = nil          // the frame's vertex records 1/60 s earlier (the look's scene pass)
    private(set) var previousPositions: MTLBuffer? = nil   // this encode's buffer 3: them, then the round sky's vertices as they are
    private var previousRing: [MTLBuffer] = []
    private var previousRingIndex = 0
    var callMotion: [Int: SIMD2<Float>] = [:]
    var carCalls = Set<Int>()
    var lookHidden = Set<Int>()
    var lookLightGain: Float = 1
    /// The x placement (scale, offset) of the first 3D draw the last encode drew (the look's screen projection).
    var firstScenePlacement: (scale: Float, offset: Float)? = nil
    /// Samples per pixel of the target being encoded: the look's passes are single-sample.
    var targetSamples: Int { pass == .normal ? sampleCount : 1 }

    /// Single resources folder: textures/<KEY>.png,
    /// textures/aliases.json, models/<OBJ>[_LOD<n>].glb.
    public var resources: URL? {
        get { textures.resources }
        set { textures.setResources(newValue); models.setResources(newValue); reloadBodySmoothing() }
    }

    /// Optional texture pack: a folder with the same textures/ layout, searched
    /// before the resources folder (RHLETextureCache). nil = none.
    public var texturePack: URL? {
        get { textures.texturePack }
        set { textures.setTexturePack(newValue) }
    }

    /// The pack whose models/ folder is searched first (models and body_smoothing.json).
    public var modelPack: URL? {
        get { models.pack }
        set { models.setPack(newValue); reloadBodySmoothing() }
    }

    func reloadBodySmoothing() {
        bodySmoothing = RHLEBodySmoothing(resources: models.resources, pack: models.pack)
        forest.modelFolder = treeModelFolder
    }
    /// The model trees' folder (RHLEForestModels): the pack's models/trees/ when it has trees.json, else the resources folder's.
    var treeModelFolder: URL? {
        [models.pack, models.resources].compactMap { $0?.appendingPathComponent("models/trees") }
            .first { FileManager.default.fileExists(atPath: $0.appendingPathComponent("trees.json").path) }
    }

    public init?(device: MTLDevice? = nil, colorFormat: MTLPixelFormat = .rgba8Unorm, depthFormat: MTLPixelFormat = .depth32Float,
                 sampleCount: Int = 1, resources: URL? = nil, precompile: Bool = true) {
        guard let dev = device ?? MTLCreateSystemDefaultDevice(), let q = dev.makeCommandQueue() else { return nil }
        self.device = dev
        queue = q
        self.colorFormat = colorFormat
        self.depthFormat = depthFormat
        self.sampleCount = sampleCount
        do { library = try dev.makeLibrary(source: RHLEShaders.librarySource, options: nil) } catch {
            FileHandle.standardError.write("RHLE shader compile failed: \(error)\n".data(using: .utf8)!)
            return nil
        }
        textures = RHLETextureCache(device: dev, resources: resources)
        models = RHLEModelLibrary(device: dev, resources: resources)
        bodySmoothing = RHLEBodySmoothing(resources: resources, pack: nil)
        let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: 1, height: 1, mipmapped: false)
        let t = dev.makeTexture(descriptor: d)!
        var w: UInt32 = 0xFFFFFFFF
        t.replace(region: MTLRegionMake2D(0, 0, 1, 1), mipmapLevel: 0, withBytes: &w, bytesPerRow: 4)
        dummy = t
        if precompile { _ = self.precompile() }
    }

    // MARK: pipelines

    public enum BlendKind: Int { case opaque = 0, alpha = 1, additive = 2, mulDst = 3 }

    /// Create every pipeline the census lists (generated functions x blend
    /// kind), plus the uber fallback and the GLB-substitute variants, so
    /// nothing is compiled while the game runs. Multisampled: the opaque ones
    /// with alpha-to-coverage too (high-quality cut-outs). Returns (count, ms).
    @discardableResult
    public func precompile() -> (pipelines: Int, ms: Double) {
        let t0 = Date()
        let multisampled = sampleCount > 1
        let coverage = multisampled ? [false, true] : [false]
        let depthOutputs = multisampled ? [true, false] : [true]
        for (fn, bk) in RHLECombinersGen.pipelines {
            let blend = BlendKind(rawValue: bk) ?? .opaque
            for a2c in coverage where !a2c || blend == .opaque {
                for wd in depthOutputs {
                    _ = pipeline(fragment: fn, blend: blend, glb: false, alphaToCoverage: a2c, writesDepth: wd)
                    _ = pipeline(fragment: fn, blend: blend, glb: true, alphaToCoverage: a2c, writesDepth: wd)
                }
            }
        }
        for bk in [BlendKind.opaque, .alpha, .additive, .mulDst] {
            for wd in depthOutputs { _ = pipeline(fragment: "rhle_fs", blend: bk, glb: false, writesDepth: wd) }
        }
        if multisampled { for wd in depthOutputs { _ = pipeline(fragment: "rhle_fs", blend: .opaque, glb: false, alphaToCoverage: true, writesDepth: wd) } }
        for (fn, vs) in RHLEForest.pipelineFunctions {   // the forest's (high quality)
            for a2c in coverage { for wd in depthOutputs { _ = pipeline(fragment: fn, blend: .opaque, glb: false, alphaToCoverage: a2c, writesDepth: wd, vertex: vs) } }
        }
        return (pipelines.count, Date().timeIntervalSince(t0) * 1000)
    }

    func pipeline(fragment: String, blend: BlendKind, glb: Bool, alphaToCoverage: Bool = false, writesDepth: Bool = true,
                  environment: Bool = false, lookTargets: Bool = false, vertex: String? = nil) -> MTLRenderPipelineState? {
        if pass == .lookShadow { return shadowPipeline(glb: glb) }
        let look = pass == .lookScene && !environment
        let key = "\(fragment)|\(blend.rawValue)|\(glb ? 1 : 0)\(alphaToCoverage ? "|a2c" : "")\(writesDepth ? "" : "|nd")\(environment ? "|env" : "")\(look ? (lookTargets ? "|look" : "|lookc") : "")" + (vertex.map { "|v=" + $0 } ?? "")
        if let p = pipelines[key] { return p }
        let constants = MTLFunctionConstantValues()
        var wd = writesDepth
        constants.setConstantValue(&wd, type: .bool, index: 0)
        var lk = look
        constants.setConstantValue(&lk, type: .bool, index: 1)
        guard let ff = try? library.makeFunction(name: fragment, constantValues: constants) else { return nil }
        let d = MTLRenderPipelineDescriptor()
        d.vertexFunction = library.makeFunction(name: vertex ?? (environment ? "rhle_vs_env" : (glb ? "rhle_vs_glb" : "rhle_vs")))
        d.fragmentFunction = ff
        d.colorAttachments[0].pixelFormat = environment ? .rgba8Unorm : (look ? RHLELook.colorFormat : colorFormat)
        d.depthAttachmentPixelFormat = environment ? RHLEEnvironmentMap.depthFormat : (look ? RHLELook.depthFormat : depthFormat)
        if environment { d.stencilAttachmentPixelFormat = RHLEEnvironmentMap.depthFormat }
        d.rasterSampleCount = environment || look ? 1 : sampleCount
        if look {   // the normal and motion targets: written, never blended, by the draws that are surfaces (opaque or depth-writing)
            d.colorAttachments[1].pixelFormat = RHLELook.normalFormat
            d.colorAttachments[2].pixelFormat = RHLELook.motionFormat
            if !lookTargets { d.colorAttachments[1].writeMask = []; d.colorAttachments[2].writeMask = [] }
        }
        d.isAlphaToCoverageEnabled = alphaToCoverage
        let ca = d.colorAttachments[0]!
        switch blend {
        case .opaque: ca.isBlendingEnabled = false
        case .alpha:
            ca.isBlendingEnabled = true
            ca.sourceRGBBlendFactor = .sourceAlpha; ca.destinationRGBBlendFactor = .oneMinusSourceAlpha
            ca.sourceAlphaBlendFactor = .zero; ca.destinationAlphaBlendFactor = .one
        case .additive:
            ca.isBlendingEnabled = true
            ca.sourceRGBBlendFactor = .sourceAlpha; ca.destinationRGBBlendFactor = .one
            ca.sourceAlphaBlendFactor = .zero; ca.destinationAlphaBlendFactor = .one
        case .mulDst:
            ca.isBlendingEnabled = true
            ca.sourceRGBBlendFactor = .sourceAlpha; ca.destinationRGBBlendFactor = .zero
            ca.sourceAlphaBlendFactor = .zero; ca.destinationAlphaBlendFactor = .one
        }
        let p = try? device.makeRenderPipelineState(descriptor: d)
        pipelines[key] = p
        stats.pipelines = pipelines.count
        return p
    }

    /// The look's shadow pass: depth only, the draw list's world positions (or the GLB's MV * position) from the sun.
    func shadowPipeline(glb: Bool) -> MTLRenderPipelineState? {
        let key = "shadow|\(glb ? 1 : 0)"
        if let p = pipelines[key] { return p }
        let d = MTLRenderPipelineDescriptor()
        d.vertexFunction = library.makeFunction(name: glb ? "rhle_vs_shadow_glb" : "rhle_vs_shadow")
        d.fragmentFunction = library.makeFunction(name: "rhle_fs_shadow")
        d.depthAttachmentPixelFormat = RHLELook.shadowFormat
        let p = try? device.makeRenderPipelineState(descriptor: d)
        pipelines[key] = p
        return p
    }

    /// Every census pipeline of the look's scene pass, so that nothing compiles while it runs (the first frame with the look on).
    private var lookPrecompiled = false
    func precompileLook() {
        guard !lookPrecompiled else { return }
        lookPrecompiled = true
        let saved = pass
        pass = .lookScene
        for (fn, bk) in RHLECombinersGen.pipelines {
            let blend = BlendKind(rawValue: bk) ?? .opaque
            for targets in blend == .opaque ? [true] : [true, false] {
                _ = pipeline(fragment: fn, blend: blend, glb: false, lookTargets: targets)
                _ = pipeline(fragment: fn, blend: blend, glb: true, lookTargets: targets)
            }
        }
        for bk in [BlendKind.opaque, .alpha, .additive, .mulDst] {
            for targets in [true, false] { _ = pipeline(fragment: "rhle_fs", blend: bk, glb: false, lookTargets: targets) }
        }
        for (fn, vs) in RHLEForest.pipelineFunctions { _ = pipeline(fragment: fn, blend: .opaque, glb: false, lookTargets: true, vertex: vs) }
        pass = saved
    }

    /// An environment face's depth state: as depthState, and every fragment that passes sets the coverage stencil to 1.
    func environmentDepthState(compare: Bool, update: Bool) -> MTLDepthStencilState? {
        let key = "env\(compare)\(update)"
        if let s = depthStates[key] { return s }
        let d = MTLDepthStencilDescriptor()
        d.depthCompareFunction = compare ? .lessEqual : .always
        d.isDepthWriteEnabled = update
        let st = MTLStencilDescriptor()
        st.stencilCompareFunction = .always
        st.depthStencilPassOperation = .replace
        d.frontFaceStencil = st; d.backFaceStencil = st
        let s = device.makeDepthStencilState(descriptor: d)
        depthStates[key] = s
        return s
    }

    /// An environment face's coverage pass: alpha 1 where the face's draws set the stencil.
    lazy var environmentCoverage: (pipeline: MTLRenderPipelineState, depth: MTLDepthStencilState)? = {
        let d = MTLRenderPipelineDescriptor()
        d.vertexFunction = library.makeFunction(name: "rhle_vs_fullscreen")
        d.fragmentFunction = library.makeFunction(name: "rhle_fs_coverage")
        d.colorAttachments[0].pixelFormat = .rgba8Unorm
        d.colorAttachments[0].writeMask = .alpha
        d.depthAttachmentPixelFormat = RHLEEnvironmentMap.depthFormat
        d.stencilAttachmentPixelFormat = RHLEEnvironmentMap.depthFormat
        let sd = MTLDepthStencilDescriptor()
        sd.depthCompareFunction = .always
        sd.isDepthWriteEnabled = false
        let st = MTLStencilDescriptor()
        st.stencilCompareFunction = .equal
        sd.frontFaceStencil = st; sd.backFaceStencil = st
        guard let p = try? device.makeRenderPipelineState(descriptor: d), let ds = device.makeDepthStencilState(descriptor: sd) else { return nil }
        return (p, ds)
    }()

    func depthState(compare: Bool, update: Bool) -> MTLDepthStencilState? {
        let key = "\(compare)\(update)"
        if let s = depthStates[key] { return s }
        let d = MTLDepthStencilDescriptor()
        d.depthCompareFunction = compare ? .lessEqual : .always
        d.isDepthWriteEnabled = update
        let s = device.makeDepthStencilState(descriptor: d)
        depthStates[key] = s
        return s
    }

    /// Address modes follow the references/display-lists-and-textures.md effective mode of the decoded image:
    /// a clamped axis was decoded at tile size (mask repeats inside baked in),
    /// a wrapped/mirrored axis at its 2^mask period.
    /// High quality: `anisotropic` (16x) on mipmapped 3D surfaces.
    func sampler(modeS: Int, modeT: Int, linear: Bool, mip: Bool = false, anisotropic: Bool = false) -> MTLSamplerState? {
        func mode(_ m: Int) -> MTLSamplerAddressMode { m == 2 ? .clampToEdge : (m == 1 ? .mirrorRepeat : .repeat) }
        let key = "\(modeS)\(modeT)\(linear)\(mip)" + (anisotropic ? "a" : "")
        if let s = samplers[key] { return s }
        let d = MTLSamplerDescriptor()
        d.sAddressMode = mode(modeS); d.tAddressMode = mode(modeT)
        d.minFilter = linear ? .linear : .nearest
        d.magFilter = linear ? .linear : .nearest
        if mip { d.mipFilter = .linear }
        if mip && anisotropic { d.maxAnisotropy = RHLERenderer.maxAnisotropy }
        d.normalizedCoordinates = true
        let s = device.makeSamplerState(descriptor: d)
        samplers[key] = s
        return s
    }

    static func shiftFactor(_ sh: Int) -> Float {
        if sh == 0 { return 1 }
        if sh <= 10 { return 1 / Float(1 << sh) }
        return Float(1 << (16 - sh))
    }

    /// Final-cycle blender -> fixed-function blend kind.
    /// Mirrored by tools/render/gen_combiners.py blend_kind().
    static func blendKind(omL: UInt32, cycle: Int) -> (BlendKind, finalInShader: Bool, bl0: SIMD4<Int32>, bl1: SIMD4<Int32>, cyc0InShader: Bool) {
        let forceBl = omL & 0x4000 != 0
        let bl0 = SIMD4<Int32>(Int32((omL >> 30) & 3), Int32((omL >> 26) & 3), Int32((omL >> 22) & 3), Int32((omL >> 18) & 3))
        let bl1c = SIMD4<Int32>(Int32((omL >> 28) & 3), Int32((omL >> 24) & 3), Int32((omL >> 20) & 3), Int32((omL >> 16) & 3))
        let finalBl = cycle == 1 ? bl1c : bl0
        var bl1 = finalBl
        let cyc0 = cycle == 1 && bl0.x != 1 && bl0.z != 1 && !(bl0.x == 0 && bl0.z == 0 && bl0.y == 0)
        // Final blender cycle. In-shader formula: rgb = P*A + M*B.
        //  - M = MEM with FORCE_BL: fixed-function blending (shader outputs P, A).
        //  - M = MEM without FORCE_BL (AA opaque surfaces): opaque P (edge AA ignored).
        //  - no MEM operand: evaluated in the shader, written opaque.
        //  - copy / fill: pass-through.
        var blend = BlendKind.opaque
        var inShader = true
        let passP = finalBl.x == 1 ? Int32(0) : finalBl.x
        if cycle <= 1 {
            if finalBl.z == 1 || finalBl.x == 1 {
                if forceBl && finalBl.z == 1 {
                    inShader = false
                    switch finalBl.w {
                    case 0: blend = .alpha        // P*A + MEM*(1-A)
                    case 1, 2: blend = .additive  // P*A + MEM*(MEM_A|1)
                    default: blend = .mulDst      // P*A + MEM*0
                    }
                } else {
                    bl1 = SIMD4(0, 3, passP, 0)   // 0*0 + P*1
                }
            }
        } else {
            bl1 = SIMD4(0, 3, 0, 0)               // combined colour as is
        }
        return (blend, inShader, bl0, bl1, cyc0)
    }

    // MARK: per-draw state

    struct DrawState {
        var u = RHLEDrawU()
        var fragment = "rhle_fs"
        var generated = false
        var blend = BlendKind.opaque
        var zcmp = false, zupd = false, decal = false
        var linear = false
        var alphaToCoverage = false
        var writesDepth = true      // false: the rasterised per-sample depth (multisampled, no prim depth; RHLEShaders FOut)
        var lookTargets = false     // the look's scene pass: the draw writes the normal / motion targets (a surface)
    }

    /// NEW (view only, high quality; Rush2049-Win/src/hle_render.c smoke_near_fade, which has the measurements): the game's smoke puffs
    /// fade out as they come near the eye or grow over a large part of the screen. The game draws them with no near clipping (F3DEX2.NoN),
    /// so a puff the camera passes covers the bottom of the screen with one flat grey quad for a frame or two. The fade is the smaller of:
    /// by distance, fully shown from smokeFadeFar, gone at smokeFadeNear (clip w, 16 units per foot); by size, fully shown up to
    /// smokeFadeSmall of the screen, gone at smokeFadeLarge (NDC area: the whole screen is 4). A puff with a vertex at or behind the eye
    /// plane is gone. Returns the alpha factor: 1 none, 0 nothing left.
    static let smokeFadeNear: Float = 2 * 16, smokeFadeFar: Float = 5 * 16, smokeFadeSmall: Float = 0.5, smokeFadeLarge: Float = 1
    static func smokeNearFade(_ d: RHLEDraw, vertices: Data) -> Float {
        let stride = RHLEFrame.vertexStride
        guard (d.first + d.n) * stride <= vertices.count else { return 1 }
        var nearest = Float.greatestFiniteMagnitude, area: Float = 0, behind = false
        vertices.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            var t = 0
            while t + 3 <= d.n && !behind {
                var x = SIMD3<Float>(), y = SIMD3<Float>()
                for k in 0..<3 {
                    let o = (d.first + t + k) * stride
                    let px = raw.loadUnaligned(fromByteOffset: o, as: Float.self), py = raw.loadUnaligned(fromByteOffset: o + 4, as: Float.self)
                    let pw = raw.loadUnaligned(fromByteOffset: o + 12, as: Float.self)
                    if !(pw > 0) { behind = true; break }
                    nearest = min(nearest, pw)
                    x[k] = px / pw; y[k] = py / pw
                }
                if !behind { area += abs((x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0])) * 0.5 }
                t += 3
            }
        }
        if behind { return 0 }
        let byDistance = (nearest - smokeFadeNear) / (smokeFadeFar - smokeFadeNear)
        let bySize = (smokeFadeLarge - area) / (smokeFadeLarge - smokeFadeSmall)
        return min(1, max(0, min(byDistance, bySize)))
    }

    func drawState(_ d: RHLEDraw, sx: Float) -> DrawState {
        var s = DrawState()
        let omH = d.omH, omL = d.omL
        let cyc = Int((omH >> 20) & 3)
        let w0 = d.combW0, w1 = d.combW1
        s.u.c0 = SIMD4(Int32((w0 >> 20) & 0xF), Int32((w1 >> 28) & 0xF), Int32((w0 >> 15) & 0x1F), Int32((w1 >> 15) & 0x7))
        s.u.a0 = SIMD4(Int32((w0 >> 12) & 0x7), Int32((w1 >> 12) & 0x7), Int32((w0 >> 9) & 0x7), Int32((w1 >> 9) & 0x7))
        s.u.c1 = SIMD4(Int32((w0 >> 5) & 0xF), Int32((w1 >> 24) & 0xF), Int32(w0 & 0x1F), Int32((w1 >> 6) & 0x7))
        s.u.a1 = SIMD4(Int32((w1 >> 21) & 0x7), Int32((w1 >> 3) & 0x7), Int32((w1 >> 18) & 0x7), Int32(w1 & 0x7))
        func c4(_ a: SIMD4<UInt8>) -> SIMD4<Float> { SIMD4(Float(a.x), Float(a.y), Float(a.z), Float(a.w)) / 255 }
        s.u.prim = c4(d.prim); s.u.env = c4(d.env); s.u.fogc = c4(d.fogc); s.u.blendc = c4(d.blendc)
        let f16 = d.fillColor >> 16
        s.u.fill = SIMD4(Float((f16 >> 11) & 31) / 31, Float((f16 >> 6) & 31) / 31, Float((f16 >> 1) & 31) / 31, 1)
        s.linear = ((omH >> 12) & 3) == 2 && cyc != 2
        var ac: Int32 = 0
        if omL & 3 == 1 { ac = 1 }
        let forceBl = omL & 0x4000 != 0
        if omL & 0x2000 != 0 && !forceBl { ac = 2 }       // ALPHA_CVG_SEL: texture-edge cut-out
        s.u.mode = SIMD4(Int32(cyc), Int32(d.kind), ac, 0)
        let bk = RHLERenderer.blendKind(omL: omL, cycle: cyc)
        s.u.bl0 = bk.bl0; s.u.bl1 = bk.bl1
        if bk.cyc0InShader { s.u.mode.w = 1 }
        s.blend = bk.0
        s.u.misc = SIMD4(Float(d.primLod) / 255, (omL & 4) != 0 ? Float(d.primZ) / 32767 : -1, bk.finalInShader ? 1 : 0, sx)
        s.writesDepth = targetSamples == 1 || (omL & 4) != 0
        s.zcmp = (omL >> 4) & 1 == 1 && d.geomBits & 1 == 1 || ((omL >> 4) & 1 == 1 && d.kind != 0)
        s.zupd = (omL >> 5) & 1 == 1
        s.decal = (omL >> 10) & 3 == 3
        // fragment function: generated per combiner key, else uber
        if cyc == 3 { s.fragment = "rhle_fs_fill"; s.generated = true }
        else if cyc == 2 { s.fragment = "rhle_fs_copy"; s.generated = true }
        else if let fn = RHLECombinersGen.functions[RHLECombinersGen.Key(w0: w0, w1: w1, cycle: UInt32(cyc))] {
            s.fragment = fn; s.generated = true
        }
        if !config.useGenerated { s.fragment = "rhle_fs"; s.generated = false }
        // high quality, multisampled: an opaque alpha-tested cut-out writes its coverage from alpha instead of discarding
        if config.highQuality && targetSamples > 1 && s.blend == .opaque && (ac == 1 || ac == 2) && cyc <= 1 {
            s.alphaToCoverage = true
            s.u.lod.z = 1
        }
        // high quality: sample with the pixel-centre derivatives (RHLEShaders VOut.stCenter, rhle_texels)
        if config.highQuality { s.u.lod.w = 1 }
        return s
    }

    // MARK: encode

    func vertexBuffer(_ data: Data) -> MTLBuffer? {
        let n = max(16, data.count)
        if ring.count < RHLERenderer.vertexRingSize { ring.append(device.makeBuffer(length: n, options: .storageModeShared)!) }
        ringIndex = (ringIndex + 1) % ring.count
        if ring[ringIndex].length < n { ring[ringIndex] = device.makeBuffer(length: n * 3 / 2, options: .storageModeShared)! }
        let b = ring[ringIndex]
        data.withUnsafeBytes { b.contents().copyMemory(from: $0.baseAddress!, byteCount: data.count) }
        return b
    }

    /// Encode one frame into an open render pass of `width` x `height` target
    /// pixels (colour + depth attachments in this renderer's formats). The
    /// renderer keeps up to 3 frames of vertex data in flight. `vertices`
    /// (same count and layout as frame.vertexData) replaces the frame's own:
    /// draw-time interpolation (gcb_hle_blend_verts, references/display-lists-and-textures.md).
    public func encode(_ frame: RHLEFrame, into enc: MTLRenderCommandEncoder, width: Int, height: Int, onlyDraw: Int? = nil,
                       vertices: Data? = nil) {
        // NEW: a covering wide picture (the title screen, RHLEBackdrop) stands for the background's own draws
        if drawFilter == nil, pass == .normal, !backdrop.encoding, let keep = backdrop.coverKeep, let r = backdrop.ready, r.frame === frame,
           r.width == width, r.height == height {
            drawFilter = { $0 >= keep.count || !keep[$0] }
            defer { drawFilter = nil }
            encodeFrame(frame, into: enc, width: width, height: height, onlyDraw: onlyDraw, vertices: vertices)
            return
        }
        encodeFrame(frame, into: enc, width: width, height: height, onlyDraw: onlyDraw, vertices: vertices)
    }

    private func encodeFrame(_ frame: RHLEFrame, into enc: MTLRenderCommandEncoder, width: Int, height: Int, onlyDraw: Int?,
                             vertices: Data?) {
        textures.beginFrame()
        textureArea?.beginFrame()
        var vdata = (vertices?.count == frame.vertexData.count) ? vertices! : frame.vertexData
        // glyphs of font pages with glyph cells drawn from their cells (RHLEGlyphCells.swift)
        if let fitted = RHLEGlyphCells.fitted(frame, vertices: vdata, page: { self.textures.glyphPage($0) }) { vdata = fitted }
        // high quality: the sky's panels on their surface of revolution, after the frame's vertices
        let sky = config.highQuality && config.roundSky ? RHLESkyDome(frame: frame, vertices: vdata, axis: skyAxis) : nil
        if let sky = sky { vdata.append(sky.vertexData) }
        guard let vbuf = vertexBuffer(vdata) else { return }
        previousPositions = nil
        if pass == .lookScene, var prev = previousVertices, prev.count <= vdata.count {
            if vdata.count > prev.count { prev.append(vdata[prev.count...]) }
            let n = max(16, prev.count)
            if previousRing.count < 3 { previousRing.append(device.makeBuffer(length: n, options: .storageModeShared)!) }
            previousRingIndex = (previousRingIndex + 1) % previousRing.count
            if previousRing[previousRingIndex].length < n { previousRing[previousRingIndex] = device.makeBuffer(length: n * 3 / 2, options: .storageModeShared)! }
            prev.withUnsafeBytes { previousRing[previousRingIndex].contents().copyMemory(from: $0.baseAddress!, byteCount: prev.count) }
            previousPositions = previousRing[previousRingIndex]
        }
        // car paint reflections: the environment (texture 8) and this frame's camera / body calls
        let scene = reflecting && environment?.ready == true ? environmentScene(frame) : nil
        enc.setFragmentTexture(scene != nil ? environment!.cube : (environment?.black ?? blackCube), index: 8)
        enc.setFragmentSamplerState(environmentSampler, index: 8)
        enc.setVertexBuffer(vbuf, offset: 0, index: 0)
        var drawView = view
        drawView.motion = SIMD4(0, 0, previousPositions != nil ? 1 : 0, 0)
        enc.setVertexBytes(&drawView, length: MemoryLayout<RHLEViewU>.stride, index: 2)
        enc.setVertexBuffer(previousPositions ?? vbuf, offset: 0, index: 3)
        firstScenePlacement = nil
        enc.setCullMode(.none)    // face culling was done by the interpreter (ucode semantics)
        enc.setDepthClipMode(.clamp)  // F3DEX2.NoN: no near clipping; the RDP clamps z (HUD 3D icons)
        let fbW = Float(frame.fbW), fbH = Float(frame.fbH)
        let sx = Float(width) / fbW, sy = Float(height) / fbH
        let squeeze = (4.0 / 3.0) / config.aspect
        var layout: RHLEWidescreenLayout? = nil
        if config.raceLayout {
            if let c = layoutCache, c.frame === frame, c.width == width, c.height == height { layout = c.layout }
            else {
                layout = RHLEWidescreenLayout(frame: frame, width: width, height: height, squeeze: squeeze)
                layoutCache = (frame, width, height, layout)
            }
        }
        layoutViewWidening = layout?.maxViewWidening ?? 1
        func placement(_ i: Int) -> RHLEWidescreenLayout.Placement { layout?.placements[i] ?? RHLEWidescreenLayout.Placement() }
        var pixelFog: RHLEPixelFog? = nil
        if config.highQuality && config.pixelFog {
            if let c = fogCache, c.frame === frame { pixelFog = c.fog }
            else { pixelFog = RHLEPixelFog(frame: frame); fogCache = (frame, pixelFog!) }
        }
        // substituted object calls
        var subst: [Int: RHLEModel] = [:]       // call index -> model
        if config.substituteModels && !models.isEmpty {
            // a car's SHEEN shell is drawn right after its body with the sheen's own palette: it takes the paint of that body call
            typealias Paint = (primary: Int?, trim: (second: Int, third: Int)?, colors: (UInt16, UInt16, UInt16)?)
            var bodyPaint: [Substring: Paint] = [:]   // "CAR<n>" -> the paint of its last FRAME1 call
            for (ci, c) in frame.calls.enumerated() where c.objectIndex >= 0 && c.objectIndex < frame.objects.count {
                let name = frame.objects[c.objectIndex].name
                var paint: Paint = (paintIndex?(c.paintColor), nil, nil)
                if let k2 = paintIndex?(c.paintColor2), let k3 = paintIndex?(c.paintColor3) { paint.trim = (k2, k3) }
                if name.hasPrefix("CAR") { paint.colors = (c.paintColor, c.paintColor2, c.paintColor3) }
                if name.hasPrefix("CAR"), let r = name.range(of: "FRAME1") { bodyPaint[name[..<r.lowerBound]] = paint }
                else if name.hasPrefix("CAR"), name.hasSuffix("SHEEN") { paint = bodyPaint[name.dropLast(5)] ?? (nil, nil, nil) }
                let biased = max(0, c.lod - config.modelLodBias)
                if biased != c.lod, let m = models.model(name: name, lod: biased, paint: paint.primary, trim: paint.trim, colors: paint.colors),
                   config.highQuality || !m.highQualityOnly {
                    subst[ci] = m
                } else if let m = models.model(name: name, lod: c.lod, paint: paint.primary, trim: paint.trim, colors: paint.colors),
                          config.highQuality || !m.highQualityOnly { subst[ci] = m }
            }
        }
        if traceModels {   // RUSH_HLE_TRACE=models: which car objects the frame calls and how many calls have a substitute
            modelTraceFrames += 1
            if modelTraceFrames % 120 == 1 {
                let carCalls = Set(frame.calls.compactMap { c -> String? in
                    guard c.objectIndex >= 0, c.objectIndex < frame.objects.count else { return nil }
                    let name = frame.objects[c.objectIndex].name
                    let k = [c.paintColor, c.paintColor2, c.paintColor3].map { paintIndex?($0).map(String.init) ?? "-" }.joined(separator: "-")
                    return name.hasPrefix("CAR") ? "\(name)_LOD\(c.lod) paint \(k)" : nil
                }).sorted()
                FileHandle.standardError.write(Data("[models] \(models.resources?.path ?? "no resources"): \(models.files.count) files, \(frame.calls.count) object calls, \(subst.count) substituted; car calls \(carCalls)\n".utf8))
            }
        }
        let smoothed = config.highQuality && config.smoothBodies ? smoothBodyDraws(frame, substituted: subst) : [:]
        // high quality: the volumetric trees and forest walls of the draws this pass draws (RHLEForest)
        let forestFrame = config.highQuality && config.trees3D
            ? forest.prepare(frame, vertices: vdata, previous: pass == .lookScene ? previousVertices : nil, filter: drawFilter,
                             placement: { i in let p = placement(i); return (p.scale ?? squeeze, p.offset) })
            : nil
        lastForest = forestFrame
        var zimg: UInt32 = 0
        let lastCimg = frame.draws.last?.cimgAddr ?? 0
        encodeBackdropSides(frame, into: enc, width: width, height: height)   // high quality, a front-end screen: the sides first
        var modelsDrawn = Set<Int>()   // the calls whose GLB substitute this pass has drawn
        for (i, d) in frame.draws.enumerated() {
            if let only = onlyDraw, i > only { break }
            if d.n == 0 { stats.drawsSkipped += 1; continue }
            if let filter = drawFilter, !filter(i) { continue }
            if pass != .normal && lookHidden.contains(i) { continue }
            let name = frame.objectName(ofDraw: d)
            if !name.isEmpty && config.hiddenObjects.contains(name) { stats.objectsHidden += 1; continue }
            if d.kind == 2 && i + 1 < frame.draws.count && zimg == 0 && d.cimgAddr != lastCimg { zimg = d.cimgAddr }
            if d.kind == 2 && d.cimgAddr == zimg && zimg != 0 { stats.drawsSkipped += 1; continue }   // z clear
            if d.kind == 0 && firstScenePlacement == nil { let p = placement(i); firstScenePlacement = (p.scale ?? squeeze, p.offset) }
            if d.call >= 0, let m = subst[d.call] {
                // at the first of the call's draws this pass draws: its first draw may be empty (every triangle culled by the
                // interpreter) or left out of the pass, and the GLB was then never drawn
                if modelsDrawn.insert(d.call).inserted {
                    drawModel(m, call: frame.calls[d.call], callIndex: d.call, frame: frame, enc: enc, width: width, height: height, sx: sx,
                              sy: sy, squeeze: squeeze, placement: placement(i))
                }
                continue
            }
            if let ff = forestFrame, let plan = ff.plans[i] {
                let p = placement(i)
                drawForest(plan, forest: ff, d: d, frame: frame, enc: enc, width: width, height: height, sx: sx, sy: sy, squeeze: squeeze,
                           scissorX: p.scissorX, fog: pixelFog?.params[i])
                stats.drawsSubmitted += 1
                continue
            }
            let smokeFade = config.highQuality && d.kind == 0 && name.hasPrefix("SMOKE") ? RHLERenderer.smokeNearFade(d, vertices: vdata) : 1
            if smokeFade <= 0 { stats.drawsSkipped += 1; continue }   // a smoke puff at the eye: faded out
            var s = drawState(d, sx: sx)
            if smokeFade < 1 { s.u.nearFade.x = smokeFade }
            if pass == .lookScene { setLookTargets(&s, d: d, car: d.call >= 0 && carCalls.contains(d.call)) }
            if let fog = pixelFog?.params[i] { s.u.fogp = SIMD4(1, fog.x, fog.y, 0) }
            if let sc = scene, d.call >= 0, sc.sheenCalls.contains(d.call) {   // an N64 car's SHEEN shell: the real environment
                setReflection(&s.u, scene: sc, mode: 2, strength: 0.6, f0: 0.04, blur: 1.5)
                s.u.camRight.w = 1 / max(512 * d.texScale.x, 1e-6); s.u.camUp.w = 1 / max(512 * d.texScale.y, 1e-6)
            }
            let place = placement(i)
            var xform = SIMD4<Float>(place.scale ?? squeeze, place.offset, 0, 0)
            enc.setVertexBytes(&xform, length: MemoryLayout<SIMD4<Float>>.stride, index: 1)
            if (d.omH >> 17) & 3 != 0 && (d.omH >> 20) & 3 == 1 && d.omH & 0x10000 != 0 { stats.unmodelled += 1 }
            let cyc = Int((d.omH >> 20) & 3)
            bindTiles(d, state: &s, frame: frame, enc: enc)
            guard setState(s, d: d, enc: enc, width: width, height: height, sx: sx, sy: sy, squeeze: squeeze, glb: false,
                           scissorX: place.scissorX) else { continue }
            enc.setFragmentBytes(&s.u, length: MemoryLayout<RHLEDrawU>.stride, index: 0)
            if let sm = smoothed[i], let ib = smoothIndices {
                enc.setVertexBuffer(smoothRing[smoothRingIndex], offset: 0, index: 0)
                if pass != .normal { setCallView(enc, call: d.call) }
                enc.drawIndexedPrimitives(type: .triangle, indexCount: sm.triangles * bodySmoothing.indicesPerTriangle, indexType: .uint32,
                                          indexBuffer: ib, indexBufferOffset: 0, instanceCount: 1, baseVertex: sm.firstVertex, baseInstance: 0)
                enc.setVertexBuffer(ring[ringIndex], offset: 0, index: 0)
                if pass != .normal { enc.setVertexBytes(&drawView, length: MemoryLayout<RHLEViewU>.stride, index: 2) }
                stats.trianglesSmoothed += sm.triangles
                stats.triangles += sm.triangles * bodySmoothing.indicesPerTriangle / 3
            } else if let dome = sky, let spans = dome.spans[i] {   // the round sky: the draw's panels, each from its padded texture
                var rebind = false
                for span in spans {
                    if config.skySeams, let p = span.panel, let plan = RHLESkySeams.plan(panel: p, dome: dome, frame: frame),
                       let padded = textures.skyPanelTexture(plan, dome: dome, frame: frame) {
                        var u = s.u
                        let pad = Float(RHLESkySeams.paddingTexels)
                        u.tile.0.z -= pad; u.tile.0.w -= pad; u.tsize.0.x += 2 * pad; u.tsize.0.y += 2 * pad
                        enc.setFragmentTexture(padded, index: 0)
                        enc.setFragmentSamplerState(sampler(modeS: 2, modeT: 2, linear: true, mip: true, anisotropic: true), index: 0)
                        enc.setFragmentBytes(&u, length: MemoryLayout<RHLEDrawU>.stride, index: 0)
                        rebind = true
                    } else if rebind {
                        bindTiles(d, state: &s, frame: frame, enc: enc)
                        enc.setFragmentBytes(&s.u, length: MemoryLayout<RHLEDrawU>.stride, index: 0)
                        rebind = false
                    }
                    enc.drawPrimitives(type: .triangle, vertexStart: frame.vertexCount + span.first, vertexCount: span.count)
                    stats.triangles += span.count / 3
                }
            } else {
                enc.drawPrimitives(type: .triangle, vertexStart: d.first, vertexCount: d.n)
                stats.triangles += d.n / 3
            }
            textureArea?.add(d, frame: frame, vertexData: vdata, depthCompare: s.zcmp, depthUpdate: s.zupd)
            stats.drawsSubmitted += 1
            if s.generated { stats.generatedDraws += 1 } else {
                stats.uberDraws += 1
                stats.uberKeys.insert(String(format: "%06X:%08X:c%d", d.combW0, d.combW1, cyc))
            }
        }
        textureArea?.endFrame()
        textures.endFrame()
    }

    /// N64 viewport -> framebuffer clip (the interpreter's fb_pos), times the call's projection and model-view: model -> fb clip.
    func callClipMatrix(_ c: RHLEObjCall, frame: RHLEFrame) -> simd_float4x4 {
        let W = Float(frame.fbW), H = Float(frame.fbH)
        let vsx = Float(c.vpScale.x) / 4, vsy = Float(c.vpScale.y) / 4, vtx = Float(c.vpTrans.x) / 4, vty = Float(c.vpTrans.y) / 4
        let F = simd_float4x4(SIMD4(2 * vsx / W, 0, 0, 0), SIMD4(0, 2 * vsy / H, 0, 0), SIMD4(0, 0, 0.5, 0),
                              SIMD4(2 * vtx / W - 1, 1 - 2 * vty / H, 0.5, 1))
        return F * c.proj * c.mv            // simd matrices are the N64 row-vector matrices transposed
    }

    /// Tessellate the triangles of every smoothed body call (allowlisted, the game's own model) into this frame's smoothing
    /// buffer: draw index -> its first vertex there and its triangle count.
    func smoothBodyDraws(_ frame: RHLEFrame, substituted: [Int: RHLEModel]) -> [Int: (firstVertex: Int, triangles: Int)] {
        guard !bodySmoothing.isEmpty else { return [:] }
        let t0 = CFAbsoluteTimeGetCurrent()
        var out: [Int: (firstVertex: Int, triangles: Int)] = [:]
        smoothVertices.removeAll(keepingCapacity: true)
        let perTriangle = bodySmoothing.verticesPerTriangle
        var most = 0
        for (ci, c) in frame.calls.enumerated() where substituted[ci] == nil && c.objectIndex >= 0 && c.objectIndex < frame.objects.count {
            guard let body = bodySmoothing.bodyPrefix(object: frame.objects[c.objectIndex].name, lod: c.lod) else { continue }
            let mvpf = callClipMatrix(c, frame: frame)
            for di in c.firstDraw..<(c.firstDraw + c.drawCount) {
                let d = frame.draws[di]
                guard d.kind == 0, d.n >= 3 else { continue }
                let first = smoothVertices.count / RHLEFrame.vertexStride
                let n = bodySmoothing.tessellate(body: body, frame: frame, first: d.first, count: d.n / 3, mv: c.mv, mvpf: mvpf,
                                                 into: &smoothVertices)
                out[di] = (first, n)
                most = max(most, n)
            }
        }
        if !out.isEmpty {
            if most > smoothIndexTriangles || smoothIndices == nil {   // the pattern repeated, triangle t's vertices at t * perTriangle
                smoothIndexTriangles = max(most, 512)
                var idx: [UInt32] = []
                idx.reserveCapacity(smoothIndexTriangles * bodySmoothing.indicesPerTriangle)
                for t in 0..<smoothIndexTriangles { idx += bodySmoothing.pattern.map { $0 + UInt32(t * perTriangle) } }
                smoothIndices = idx.withUnsafeBytes { device.makeBuffer(bytes: $0.baseAddress!, length: $0.count) }
            }
            let n = smoothVertices.count
            if smoothRing.count < 3 { smoothRing.append(device.makeBuffer(length: max(n, 4096), options: .storageModeShared)!) }
            smoothRingIndex = (smoothRingIndex + 1) % smoothRing.count
            if smoothRing[smoothRingIndex].length < n { smoothRing[smoothRingIndex] = device.makeBuffer(length: n * 3 / 2, options: .storageModeShared)! }
            smoothVertices.withUnsafeBytes { smoothRing[smoothRingIndex].contents().copyMemory(from: $0.baseAddress!, byteCount: n) }
        }
        stats.smoothMs += (CFAbsoluteTimeGetCurrent() - t0) * 1000
        return out
    }

    /// Bind a draw's tiles (textures and samplers 0..7) and set its tile uniforms, as the draw list's own triangles sample them.
    func bindTiles(_ d: RHLEDraw, state s: inout DrawState, frame: RHLEFrame, enc: MTLRenderCommandEncoder) {
        let cyc = Int((d.omH >> 20) & 3)
        var tiles = [SIMD4<Float>](repeating: .zero, count: 8), tsizes = [SIMD4<Float>](repeating: .zero, count: 8)
        let lodOn = cyc == 1 && (d.omH & 0x10000) != 0 && d.kind == 0
        let hq = config.highQuality
        for k in 0..<8 {
            guard k < d.tiles.count else {
                enc.setFragmentTexture(dummy, index: k)
                enc.setFragmentSamplerState(sampler(modeS: 2, modeT: 2, linear: false), index: k)
                continue
            }
            let t = d.tiles[k]
            var tile = SIMD4<Float>(RHLERenderer.shiftFactor(t.shifts), RHLERenderer.shiftFactor(t.shiftt),
                                    Float(t.uls) / 4, Float(t.ult) / 4)
            if d.kind == 1 { tile.x = 1; tile.y = 1 }   // rects: st already per-pixel texel coords
            var tsize = SIMD4<Float>(1, 1, s.linear ? 1 : 0, 0)
            var tex: MTLTexture = dummy
            var modeS = (t.cms & 2 != 0 || t.masks == 0) ? 2 : (t.cms & 1), modeT = (t.cmt & 2 != 0 || t.maskt == 0) ? 2 : (t.cmt & 1)
            var mip = false
            if k < d.tex.count, d.tex[k] >= 0, let e = textures.texture(d.tex[k], of: frame) {
                tex = e.texture
                // high quality: the game's own textures (the resources folder's same-size PNGs too) are mipmapped for 3D surfaces
                // only (2D stays the game's texels), and not in TEXLOD draws, whose tiles are the game's own mip levels already
                // blended by the LOD fraction: a hardware chain inside each level averaged the road's alpha-0 texels into their
                // neighbours, and its alpha test (ALPHA_CVG_SEL) let the black clear through as dark specks. A larger
                // replacement is mipmapped in TEXLOD draws too: every N64 level's key resolves to the one shared image, the
                // sample (tc / tsize) is at the same place in it whichever tile, and its own chain picks the level from the
                // derivatives in the replacement's texel space. Holding tile k at chain level k (as the N64 level would be)
                // only blurred it: level k of a 4x replacement is still 4x that N64 level, and the hardware already goes there
                // when the surface is that far away.
                mip = e.mipmapped && (!hq || e.upscaled || (d.kind == 0 && !lodOn))
                stats.texturesBound += 1
                if e.substituted { stats.texturesSubstituted += 1 }
                // sample in the ORIGINAL texel space even when substituted
                let info = frame.textures[d.tex[k]]
                tsize = SIMD4(Float(info.w), Float(info.h), s.linear ? 1 : 0, 1)
                // a page with glyph cells: the page layout at the top, the cells below it
                if e.substituted, let glyphs = textures.glyphPage(info.key) {
                    let (w, h) = glyphs.sampleSize(width: e.texture.width, height: e.texture.height)
                    tsize.x = w; tsize.y = h
                    // a distance-field page: the shader reads coverage from it (tsize.w = 1 + format)
                    if glyphs.msdf != 0 { tsize.w = 1 + Float(glyphs.msdf) }
                }
                modeS = info.modeS; modeT = info.modeT
            }
            tiles[k] = tile; tsizes[k] = tsize
            enc.setFragmentTexture(tex, index: k)
            enc.setFragmentSamplerState(sampler(modeS: modeS, modeT: modeT, linear: s.linear || mip, mip: mip,
                                                anisotropic: hq && mip && d.kind == 0), index: k)
        }
        s.u.tile = (tiles[0], tiles[1], tiles[2], tiles[3], tiles[4], tiles[5], tiles[6], tiles[7])
        s.u.tsize = (tsizes[0], tsizes[1], tsizes[2], tsizes[3], tsizes[4], tsizes[5], tsizes[6], tsizes[7])
        s.u.lod = SIMD4(lodOn ? 1 : 0, Int32(max(0, d.tiles.count - 1)), s.u.lod.z, s.u.lod.w)
    }

    /// Pipeline, depth, bias, scissor. false = nothing visible (skip).
    func setState(_ s: DrawState, d: RHLEDraw, enc: MTLRenderCommandEncoder, width: Int, height: Int, sx: Float, sy: Float,
                  squeeze: Float, glb: Bool, scissorX: (Float, Float)? = nil) -> Bool {
        if pass == .lookShadow {   // the cars' depth-writing draws (opaque, or alpha-blended cut-outs), the whole map
            guard s.blend == .opaque || s.blend == .alpha, s.zupd, !s.decal, let ps = shadowPipeline(glb: glb) else { return false }
            enc.setRenderPipelineState(ps)
            enc.setDepthStencilState(depthState(compare: true, update: true))
            enc.setDepthBias(1, slopeScale: 1.5, clamp: 0)
            enc.setScissorRect(MTLScissorRect(x: 0, y: 0, width: width, height: height))
            return true
        }
        guard let ps = pipeline(fragment: s.fragment, blend: s.blend, glb: glb, alphaToCoverage: s.alphaToCoverage,
                                writesDepth: s.writesDepth, lookTargets: s.lookTargets) else { return false }
        enc.setRenderPipelineState(ps)
        enc.setDepthStencilState(depthState(compare: s.zcmp, update: s.zupd))
        if s.decal { enc.setDepthBias(-4, slopeScale: -1, clamp: 0) } else { enc.setDepthBias(0, slopeScale: 0, clamp: 0) }
        // scissor (10.2 fb px -> target px). Widescreen: a full-width scissor
        // opens to the whole target; a partial one follows the centred 4:3 squeeze.
        let fbW = Float(width) / sx
        func mapX(_ fbx: Float) -> Float { (Float(width) / 2) + (fbx * sx - Float(width) / 2) * squeeze }
        let fullW = d.scissor[0] == 0 && Float(d.scissor[2]) / 4 >= fbW
        // widescreen race layout: a view's scissor is its widened column range
        var x0 = fullW ? 0 : max(0, Int(mapX(Float(d.scissor[0]) / 4))), y0 = max(0, Int(Float(d.scissor[1]) / 4 * sy))
        var x1 = fullW ? width : min(width, Int(mapX(Float(d.scissor[2]) / 4).rounded(.up)))
        if let sxr = scissorX { x0 = max(0, Int(sxr.0.rounded())); x1 = min(width, Int(sxr.1.rounded())) }
        let y1 = min(height, Int((Float(d.scissor[3]) / 4 * sy).rounded(.up)))
        if x1 <= x0 || y1 <= y0 { stats.drawsSkipped += 1; return false }
        enc.setScissorRect(MTLScissorRect(x: x0, y: y0, width: x1 - x0, height: y1 - y0))
        return true
    }

    /// GLB substitute for one object call.
    func drawModel(_ m: RHLEModel, call c: RHLEObjCall, callIndex: Int, frame: RHLEFrame, enc: MTLRenderCommandEncoder, width: Int, height: Int,
                   sx: Float, sy: Float, squeeze: Float, placement: RHLEWidescreenLayout.Placement = .init()) {
        guard c.drawCount > 0 else { return }
        stats.callsSubstituted += 1
        var g = RHLEGlbU()
        g.mvpf = callClipMatrix(c, frame: frame)
        g.mv = c.mv
        let nl = min(2, c.nlights)
        func l4(_ v: SIMD3<Float>) -> SIMD4<Float> { SIMD4(v.x, v.y, v.z, 0) }
        g.lightCol = (l4(c.lightCol[0]), l4(c.lightCol[1]), l4(c.lightCol[2]))
        g.lightDir = (l4(c.lightDir[0]), l4(c.lightDir[1]), l4(c.lightDir[2]))
        g.fog = SIMD4(c.fogMul, c.fogOfs, placement.scale ?? squeeze, placement.offset)
        let scene = reflecting && environment?.ready == true ? environmentScene(frame) : nil
        let body = scene?.bodyCalls.contains(callIndex) == true
        if pass != .normal { setCallView(enc, call: callIndex) }
        for p in m.primitives {
            let d: RHLEDraw
            if let tile = p.n64Tile {   // game-textured: the call's draw on that tile, as it is (none this frame: nothing to draw)
                guard let k = (c.firstDraw..<(c.firstDraw + c.drawCount)).first(where: { frame.draws[$0].texTile == tile && frame.draws[$0].kind == 0 })
                else { continue }
                d = frame.draws[k]
            } else {
                d = frame.draws[c.firstDraw + min(max(0, p.drawIndex), c.drawCount - 1)]
            }
            var s = drawState(d, sx: sx)
            if pass == .lookScene { setLookTargets(&s, d: d, car: carCalls.contains(callIndex)) }
            if config.highQuality && config.pixelFog && d.geomBits & RHLEPixelFog.geometryFog != 0 {
                s.u.fogp = SIMD4(1, c.fogMul, c.fogOfs, 0)   // the call's own fog, per pixel
            }
            if body, let sc = scene {   // a GLB car body: paint, or glass a little more reflective and sharper
                if RHLEEnvironmentScene.isGlass(material: p.material) { setReflection(&s.u, scene: sc, mode: 1, strength: 0.9, f0: 0.08, blur: 0.5) }
                else { setReflection(&s.u, scene: sc, mode: 1, strength: 0.7, f0: 0.04, blur: 2) }
            }
            g.factor = p.factor
            g.normals.x = p.hasNormal ? 1 : 0
            g.flags = SIMD4(p.hasColor ? 1 : 0, (!p.hasColor && p.hasNormal && d.geomBits & 0x20000 != 0) ? 1 : 0,
                            d.geomBits & 0x10000 != 0 ? 1 : 0, Int32(nl))
            if p.n64Tile != nil {
                bindTiles(d, state: &s, frame: frame, enc: enc)   // TEXCOORD_0 are the N64's s, t: the draw's own tiles sample them
            } else {
                // TEXEL0/1 = the GLB texture in its own normalized space:
                // tc = uv*W - 0.5*bilinear (+0.5 in sample_tile) -> uv
                let lin: Float = p.linear ? 1 : 0
                let tw = Float(p.texW), th = Float(p.texH)
                let tile = SIMD4<Float>(tw, th, 0.5 * lin, 0.5 * lin), tsize = SIMD4<Float>(tw, th, lin, 1)
                s.u.tile = (tile, tile, .zero, .zero, .zero, .zero, .zero, .zero)
                s.u.tsize = (tsize, tsize, .zero, .zero, .zero, .zero, .zero, .zero)
                s.u.lod = SIMD4(0, 0, s.u.lod.z, s.u.lod.w)
                let tex = p.texture ?? dummy
                for k in 0..<8 {
                    enc.setFragmentTexture(k < 2 ? tex : dummy, index: k)
                    enc.setFragmentSamplerState(sampler(modeS: p.wrapS, modeT: p.wrapT, linear: p.linear), index: k)
                }
            }
            guard setState(s, d: d, enc: enc, width: width, height: height, sx: sx, sy: sy, squeeze: squeeze, glb: true,
                           scissorX: placement.scissorX) else { continue }
            enc.setVertexBuffer(p.vertices, offset: 0, index: 0)
            enc.setVertexBytes(&g, length: MemoryLayout<RHLEGlbU>.stride, index: 1)
            enc.setFragmentBytes(&s.u, length: MemoryLayout<RHLEDrawU>.stride, index: 0)
            if let ib = p.indices {
                enc.drawIndexedPrimitives(type: .triangle, indexCount: p.indexCount, indexType: .uint32, indexBuffer: ib, indexBufferOffset: 0)
                stats.triangles += p.indexCount / 3
            } else {
                enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: p.vertexCount)
                stats.triangles += p.vertexCount / 3
            }
            stats.drawsSubmitted += 1
        }
        enc.setVertexBuffer(ring[ringIndex], offset: 0, index: 0)   // restore the draw-list vertices
        if pass != .normal {
            var v = view
            v.motion = SIMD4(0, 0, previousPositions != nil ? 1 : 0, 0)
            enc.setVertexBytes(&v, length: MemoryLayout<RHLEViewU>.stride, index: 2)
        }
    }

    /// The look's scene pass: a draw's colour gain (the game's additive light, in HDR), its material and whether it writes the
    /// normal / motion targets (opaque draws).
    func setLookTargets(_ s: inout DrawState, d: RHLEDraw, car: Bool) {
        let material: Float = car ? 1 : (s.zupd || s.decal ? 2 : 3)
        s.lookTargets = s.blend == .opaque || s.zupd
        s.u.look = SIMD4(s.blend == .additive ? lookLightGain : 1, material, s.lookTargets ? 1 : 0, 0)
    }

    /// A GLB or smoothed call in the look's passes: the vertex shaders' view with the call's own screen motion.
    func setCallView(_ enc: MTLRenderCommandEncoder, call: Int) {
        var v = view
        let m = callMotion[call] ?? .zero
        v.motion = SIMD4(m.x, m.y, 0, 0)
        enc.setVertexBytes(&v, length: MemoryLayout<RHLEViewU>.stride, index: 2)
    }

    // MARK: car paint reflections (RHLEReflections)

    lazy var blackCube: MTLTexture = {
        let d = MTLTextureDescriptor.textureCubeDescriptor(pixelFormat: .rgba8Unorm, size: 1, mipmapped: false)
        let t = device.makeTexture(descriptor: d)!
        var black: UInt32 = 0xFF00_0000
        for face in 0..<6 { t.replace(region: MTLRegionMake2D(0, 0, 1, 1), mipmapLevel: 0, slice: face, withBytes: &black, bytesPerRow: 4, bytesPerImage: 4) }
        return t
    }()
    lazy var environmentSampler: MTLSamplerState? = {
        let d = MTLSamplerDescriptor()
        d.minFilter = .linear; d.magFilter = .linear; d.mipFilter = .linear
        d.sAddressMode = .clampToEdge; d.tAddressMode = .clampToEdge; d.rAddressMode = .clampToEdge
        return device.makeSamplerState(descriptor: d)
    }()

    func setReflection(_ u: inout RHLEDrawU, scene: RHLEEnvironmentScene, mode: Float, strength: Float, f0: Float, blur: Float) {
        u.refl = SIMD4(mode, strength, f0, blur)
        let c = scene.camera
        u.eye = SIMD4(c.eye, 1)
        u.camRight = SIMD4(c.right, 0); u.camUp = SIMD4(c.up, 0); u.camFwd = SIMD4(c.forward, 0)
    }

    /// Car paint reflections: render `faces` faces of the environment cube map around the player's car from this frame (the
    /// host calls it once per refresh, before the main pass, in the same command buffer: one face; offscreen renders: all six),
    /// then its mip levels. Nothing without high quality, reflections, or a car in the frame.
    public func updateEnvironment(_ frame: RHLEFrame, commandBuffer cb: MTLCommandBuffer, faces: Int = 1, vertices: Data? = nil) {
        guard reflecting, let scene = environmentScene(frame) else { return }
        if environment == nil {
            environment = RHLEEnvironmentMap(device: device)
            for (fn, bk) in RHLECombinersGen.pipelines {   // the face pipelines, made once so that no face compiles during play
                _ = pipeline(fragment: fn, blend: BlendKind(rawValue: bk) ?? .opaque, glb: false, writesDepth: false, environment: true)
            }
            for bk in [BlendKind.opaque, .alpha, .additive, .mulDst] {
                _ = pipeline(fragment: "rhle_fs", blend: bk, glb: false, writesDepth: false, environment: true)
            }
        }
        guard let env = environment else { return }
        let vdata = (vertices?.count == frame.vertexData.count) ? vertices! : frame.vertexData
        guard let vbuf = env.vertexBuffer(vdata, device: device) else { return }
        let n = RHLEEnvironmentMap.faceSize
        let sx = Float(n) / Float(max(frame.fbW, 1))
        for _ in 0..<max(1, min(6, faces)) {
            let rp = MTLRenderPassDescriptor()
            rp.colorAttachments[0].texture = env.cube
            rp.colorAttachments[0].slice = env.nextFace
            rp.colorAttachments[0].loadAction = .clear
            rp.colorAttachments[0].clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 0)   // nothing drawn: no coverage
            rp.colorAttachments[0].storeAction = .store
            rp.depthAttachment.texture = env.depth
            rp.depthAttachment.loadAction = .clear
            rp.depthAttachment.clearDepth = 1
            rp.depthAttachment.storeAction = .dontCare
            rp.stencilAttachment.texture = env.depth
            rp.stencilAttachment.loadAction = .clear
            rp.stencilAttachment.clearStencil = 0
            rp.stencilAttachment.storeAction = .dontCare
            guard let enc = cb.makeRenderCommandEncoder(descriptor: rp) else { return }
            enc.setStencilReferenceValue(1)
            enc.label = "environment face \(env.nextFace)"
            enc.setCullMode(.none)
            enc.setVertexBuffer(vbuf, offset: 0, index: 0)
            var vp = RHLEEnvironmentMap.faceViewProjection(env.nextFace, centre: scene.centre)
            enc.setVertexBytes(&vp, length: MemoryLayout<simd_float4x4>.stride, index: 1)
            enc.setFragmentTexture(environment?.black ?? blackCube, index: 8)
            enc.setFragmentSamplerState(environmentSampler, index: 8)
            enc.setScissorRect(MTLScissorRect(x: 0, y: 0, width: n, height: n))
            for i in scene.draws {
                let d = frame.draws[i]
                var s = drawState(d, sx: sx)
                s.alphaToCoverage = false; s.u.lod.z = 0
                bindTiles(d, state: &s, frame: frame, enc: enc)
                guard let ps = pipeline(fragment: s.fragment, blend: s.blend, glb: false, writesDepth: false, environment: true) else { continue }
                enc.setRenderPipelineState(ps)
                enc.setDepthStencilState(environmentDepthState(compare: s.zcmp, update: s.zupd))
                if s.decal { enc.setDepthBias(-4, slopeScale: -1, clamp: 0) } else { enc.setDepthBias(0, slopeScale: 0, clamp: 0) }
                enc.setFragmentBytes(&s.u, length: MemoryLayout<RHLEDrawU>.stride, index: 0)
                enc.drawPrimitives(type: .triangle, vertexStart: d.first, vertexCount: d.n)
            }
            if let coverage = environmentCoverage {
                enc.setRenderPipelineState(coverage.pipeline)
                enc.setDepthStencilState(coverage.depth)
                enc.setDepthBias(0, slopeScale: 0, clamp: 0)
                enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
            }
            enc.endEncoding()
            env.advance()
        }
        if let blit = cb.makeBlitCommandEncoder() { blit.generateMipmaps(for: env.cube); blit.endEncoding() }
    }

    // MARK: offscreen

    /// Render the frame into a width x height RGBA8 image (tools, tests).
    public func render(_ frame: RHLEFrame, width: Int, height: Int, clear: SIMD4<Double> = .init(0, 0, 0, 1),
                       onlyDraw: Int? = nil, vertices: Data? = nil) -> [UInt8]? {
        let cd = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: colorFormat, width: width, height: height, mipmapped: false)
        cd.usage = [.renderTarget, .shaderRead]
        cd.storageMode = .shared
        let dd = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: depthFormat, width: width, height: height, mipmapped: false)
        dd.usage = .renderTarget
        dd.storageMode = .private
        if sampleCount > 1 { dd.textureType = .type2DMultisample; dd.sampleCount = sampleCount }
        guard let color = device.makeTexture(descriptor: cd), let depth = device.makeTexture(descriptor: dd),
              let cb = queue.makeCommandBuffer() else { return nil }
        let rp = MTLRenderPassDescriptor()
        rp.colorAttachments[0].texture = color
        rp.colorAttachments[0].loadAction = .clear
        rp.colorAttachments[0].clearColor = MTLClearColor(red: clear.x, green: clear.y, blue: clear.z, alpha: clear.w)
        rp.colorAttachments[0].storeAction = .store
        if sampleCount > 1 {   // draw multisampled, resolve into `color`
            let md = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: colorFormat, width: width, height: height, mipmapped: false)
            md.textureType = .type2DMultisample; md.sampleCount = sampleCount
            md.usage = .renderTarget; md.storageMode = .private
            guard let ms = device.makeTexture(descriptor: md) else { return nil }
            rp.colorAttachments[0].texture = ms
            rp.colorAttachments[0].resolveTexture = color
            rp.colorAttachments[0].storeAction = .multisampleResolve
        }
        rp.depthAttachment.texture = depth
        rp.depthAttachment.loadAction = .clear
        rp.depthAttachment.clearDepth = 1.0
        rp.depthAttachment.storeAction = .dontCare
        updateEnvironment(frame, commandBuffer: cb, faces: 6, vertices: vertices)
        updateBackdrop(frame, commandBuffer: cb, width: width, height: height, vertices: vertices)
        let inline = textures.padSkyPanelsInline
        textures.padSkyPanelsInline = true    // the one frame drawn has the round sky's padded panels
        defer { textures.padSkyPanelsInline = inline }
        guard let enc = cb.makeRenderCommandEncoder(descriptor: rp) else { return nil }
        encode(frame, into: enc, width: width, height: height, onlyDraw: onlyDraw, vertices: vertices)
        enc.endEncoding()
        cb.commit()
        cb.waitUntilCompleted()
        var out = [UInt8](repeating: 0, count: width * height * 4)
        out.withUnsafeMutableBytes { color.getBytes($0.baseAddress!, bytesPerRow: width * 4, from: MTLRegionMake2D(0, 0, width, height), mipmapLevel: 0) }
        return out
    }
}
