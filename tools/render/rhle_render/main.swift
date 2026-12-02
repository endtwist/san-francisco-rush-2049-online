// tools/render/rhle_render — offscreen Metal render of a packed frame
// (rdl_dump --pack -> FRAMEDIR/frame.rdlf) through Rush2049-Mac/Sources/RenderHLE.
//
//   rhle_render FRAMEDIR OUT.png [--size 640x480] [--resources DIR] [--pack DIR] [--upto N] [--hide OBJNAME]...
//               [--aspect 16:9] [--uber] [--no-models] [--frames N] [--stats-json F] [--hq] [--race-layout] [--no-pixel-fog] [--no-reflections] [--flat-sky] [--sky-seams-off] [--flat-trees]
//               [--env-faces OUT.png]: the car reflections' environment cube (high quality), its six faces +X -X +Y -Y +Z -Z in a row
//   --calls OBJ: print each call of object OBJ (name prefix) with the output pixel its model origin projects to (review crops)
//   --hq: high quality (RHLEConfig.highQuality, mipmapped textures, 4x MSAA), as the app's View > High Quality
//   --race-layout: the widescreen race layout (RHLEWidescreenLayout)
//   --backdrop tiled|blurred: with --hq and a wide --aspect, a front-end screen's background across the sides (RHLEBackdrop)
import Foundation
import Metal
import simd

let args = CommandLine.arguments
guard args.count >= 3 else {
    print("usage: rhle_render FRAMEDIR OUT.png [--size WxH] [--resources DIR] [--pack DIR] [--upto N] [--hide OBJ]... [--aspect W:H] [--uber] [--no-models] [--frames N] [--stats-json F] [--hq]")
    exit(2)
}
var w = 640, h = 480
var resources: URL? = nil
var texturePack: URL? = nil
var upto: Int? = nil
var hide = Set<String>()
var aspect: Float = 4.0 / 3.0
var uber = false, noModels = false, highQuality = false, raceLayout = false, pixelFog = true, reflections = true, roundSky = true, skySeams = true, trees3D = true
var envFaces: String? = nil
var backdrop = RHLEBackdropStyle.none
var frames = 1
var listCalls: String? = nil
var statsJSON: String? = nil
var i = 3
while i < args.count {
    switch args[i] {
    case "--size":
        let p = args[i + 1].split(separator: "x").compactMap { Int($0) }
        if p.count == 2 { w = p[0]; h = p[1] }
        i += 1
    case "--resources": resources = URL(fileURLWithPath: args[i + 1]); i += 1
    case "--pack": texturePack = URL(fileURLWithPath: args[i + 1]); i += 1
    case "--upto": upto = Int(args[i + 1]); i += 1
    case "--hide": hide.insert(args[i + 1]); i += 1
    case "--frames": frames = Int(args[i + 1]) ?? 1; i += 1
    case "--stats-json": statsJSON = args[i + 1]; i += 1
    case "--uber": uber = true
    case "--no-models": noModels = true
    case "--hq": highQuality = true
    case "--calls": listCalls = args[i + 1]; i += 1
    case "--race-layout": raceLayout = true
    case "--backdrop": backdrop = args[i + 1] == "blurred" ? .blurred : (args[i + 1] == "tiled" ? .tiled : .none); i += 1
    case "--no-pixel-fog": pixelFog = false
    case "--no-reflections": reflections = false
    case "--flat-sky": roundSky = false
    case "--flat-trees": trees3D = false
    case "--sky-seams-off": skySeams = false
    case "--env-faces": envFaces = args[i + 1]; i += 1
    case "--aspect":
        let p = args[i + 1].split(separator: ":").compactMap { Float($0) }
        if p.count == 2 { aspect = p[0] / p[1] }
        i += 1
    default: break
    }
    i += 1
}
do {
    let tl = Date()
    let frame = try RHLEFrame(directory: URL(fileURLWithPath: args[1]))
    let loadMs = Date().timeIntervalSince(tl) * 1000
    let ti = Date()
    guard let r = RHLERenderer(resources: resources) else { print("no Metal device"); exit(1) }
    r.texturePack = texturePack
    r.modelPack = texturePack
    let initMs = Date().timeIntervalSince(ti) * 1000
    r.config.hiddenObjects = hide
    r.config.aspect = aspect
    r.config.useGenerated = !uber
    r.config.substituteModels = !noModels
    r.config.highQuality = highQuality
    r.textures.highQuality = highQuality
    if highQuality { r.sampleCount = 4 }
    r.config.raceLayout = raceLayout
    r.config.backdrop = backdrop
    r.config.pixelFog = pixelFog
    r.config.reflections = reflections
    r.config.roundSky = roundSky
    r.config.skySeams = skySeams
    r.config.trees3D = trees3D
    let precompiled = r.stats.pipelines
    if let prefix = listCalls {
        let squeeze = (4.0 / 3.0) / aspect
        for (ci, c) in frame.calls.enumerated() where c.objectIndex >= 0 && frame.objects[c.objectIndex].name.hasPrefix(prefix) {
            let W = Float(frame.fbW), H = Float(frame.fbH)
            let vsx = Float(c.vpScale.x) / 4, vsy = Float(c.vpScale.y) / 4, vtx = Float(c.vpTrans.x) / 4, vty = Float(c.vpTrans.y) / 4
            let F = simd_float4x4(SIMD4(2 * vsx / W, 0, 0, 0), SIMD4(0, 2 * vsy / H, 0, 0), SIMD4(0, 0, 0.5, 0),
                                  SIMD4(2 * vtx / W - 1, 1 - 2 * vty / H, 0.5, 1))
            let clip = F * c.proj * c.mv * SIMD4<Float>(0, 0, 0, 1)
            guard clip.w > 0 else { continue }
            let x = (clip.x / clip.w * squeeze + 1) / 2 * Float(w), y = (1 - clip.y / clip.w) / 2 * Float(h)
            print(String(format: "call %d %@ lod %d at %.0f %.0f (w %.1f)", ci, frame.objects[c.objectIndex].name, c.lod, x, y, clip.w))
        }
    }
    var px: [UInt8]? = nil
    var ms = 0.0
    for f in 0..<frames {
        if f > 0 { r.stats = RHLERenderStats() }
        let t0 = Date()
        px = r.render(frame, width: w, height: h, onlyDraw: upto)
        ms = Date().timeIntervalSince(t0) * 1000
    }
    guard let out = px else { print("render failed"); exit(1) }
    if let ef = envFaces, let env = r.environment {
        let n = RHLEEnvironmentMap.faceSize
        let buf = r.device.makeBuffer(length: n * n * 4 * 6, options: .storageModeShared)!
        let cb = r.device.makeCommandQueue()!.makeCommandBuffer()!
        let blit = cb.makeBlitCommandEncoder()!
        for face in 0..<6 {
            blit.copy(from: env.cube, sourceSlice: face, sourceLevel: 0, sourceOrigin: MTLOrigin(x: 0, y: 0, z: 0), sourceSize: MTLSize(width: n, height: n, depth: 1),
                      to: buf, destinationOffset: face * n * n * 4, destinationBytesPerRow: n * 4, destinationBytesPerImage: n * n * 4)
        }
        blit.endEncoding(); cb.commit(); cb.waitUntilCompleted()
        let p = buf.contents().assumingMemoryBound(to: UInt8.self)
        var row = [UInt8](repeating: 0, count: n * 6 * n * 4)
        for face in 0..<6 { for y in 0..<n { for x in 0..<n { for c in 0..<4 { row[(y * n * 6 + face * n + x) * 4 + c] = p[face * n * n * 4 + (y * n + x) * 4 + c] } } } }
        _ = RHLEImage.writePNG(URL(fileURLWithPath: ef), w: n * 6, h: n, rgba: row)
    }
    guard RHLEImage.writePNG(URL(fileURLWithPath: args[2]), w: w, h: h, rgba: out) else { print("png write failed"); exit(1) }
    let s = r.stats
    if s.trianglesSmoothed > 0 { print(String(format: "smoothed %d game triangles in %.2f ms", s.trianglesSmoothed, s.smoothMs)) }
    print(String(format: "rendered %dx%d: draws %d submitted (%d generated / %d uber) / %d skipped / %d hidden, tris %d, textures %d (%d substituted), calls substituted %d, pipelines %d (%d precompiled, init %.0f ms), load %.1f ms, render %.1f ms -> %@",
                 w, h, s.drawsSubmitted, s.generatedDraws, s.uberDraws, s.drawsSkipped, s.objectsHidden, s.triangles, s.texturesBound,
                 s.texturesSubstituted, s.callsSubstituted, s.pipelines, precompiled, initMs, loadMs, ms, args[2]))
    if !s.uberKeys.isEmpty { print("uber keys: \(s.uberKeys.sorted().joined(separator: " "))") }
    for (f, e) in r.models.loadErrors { print("model load error \(f): \(e)") }
    if let sj = statsJSON {
        let o: [String: Any] = ["draws": s.drawsSubmitted, "generated": s.generatedDraws, "uber": s.uberDraws,
                                "uber_keys": s.uberKeys.sorted(), "skipped": s.drawsSkipped, "triangles": s.triangles,
                                "textures_substituted": s.texturesSubstituted, "calls_substituted": s.callsSubstituted,
                                "pipelines": s.pipelines, "precompiled": precompiled, "init_ms": initMs, "render_ms": ms,
                                "unmodelled": s.unmodelled, "texcache": ["hits": r.textures.stats.hits, "misses": r.textures.stats.misses,
                                                                          "resident": r.textures.stats.resident]]
        let d = try JSONSerialization.data(withJSONObject: o, options: [.prettyPrinted, .sortedKeys])
        try d.write(to: URL(fileURLWithPath: sj))
    }
} catch {
    print("error: \(error)")
    exit(1)
}
