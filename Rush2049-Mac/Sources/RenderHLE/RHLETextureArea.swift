// RenderHLE — screen area per texture key (dev: RUSH_TEXAREA=<path>).
//
// Which N64 textures fill the screen: every 3D triangle draw is rasterised on the CPU into a small
// depth-tested grid (GRID_W x GRID_H cells over the frame), tagged with the key of the texture its
// draw samples (the draw's texture tile, else tile 0). Per key it counts the cells drawn (overdraw
// included) and the cells it holds when the frame is done (visible). Every 30 frames <path> is
// rewritten as a table, most visible first:
//
//   # frames <n> cells_per_frame <GRID_W*GRID_H>
//   key  visible  drawn  frames  w  h
//
// <path>.grid<n % 8>: the last 8 counted frames' visible key per grid cell (n: the frame count).
// RUSH_TEXAREA_SKIP=<KEY>,... leaves those keys out (a near cut-out quad hiding what shows through it).
// RUSH_TEXAREA_WIDE=<k>: the grid spans clip x -k..k (a widescreen view's sides).
// RUSH_TEXAREA_FROM=<n> leaves out the first n frames (the menus before a quick-start race).
// RUSH_TEXAREA_IMAGES=<dir> also writes each key's texels as decoded from the frame, <dir>/<KEY>.png, once.
//
// tools/remaster/texpack (texpack.py area) reads it. View only: it reads the frame, never the game.

import Foundation
import CoreGraphics
import ImageIO
import simd

final class RHLETextureArea {
    static let gridW = 160, gridH = 120
    let path: String
    let imageDir: String?
    var depth = [Float](repeating: 0, count: gridW * gridH)
    var owner = [Int32](repeating: -1, count: gridW * gridH)   // index into frameKeys
    var frameKeys: [UInt64] = []
    var frameKeyIndex: [UInt64: Int32] = [:]
    var visible: [UInt64: Int] = [:], drawn: [UInt64: Int] = [:], framesSeen: [UInt64: Int] = [:]
    var sizes: [UInt64: (Int, Int)] = [:]
    var frames = 0
    var framesSkipped = 0
    let skipFrames: Int
    /// RUSH_TEXAREA_SKIP=<KEY>,...: keys left out of the grid (a near cut-out quad hiding what shows through it).
    let skipKeys: Set<UInt64>
    /// RUSH_TEXAREA_WIDE=<k>: the grid spans clip x -k..k (a widescreen view reaches past the game's 4:3 x range).
    let wide: Float
    var counting: Bool { framesSkipped >= skipFrames }

    /// The key that stands for untextured (shade or fill colour only) triangles.
    static let untextured: UInt64 = 0

    init?(environment: [String: String] = ProcessInfo.processInfo.environment) {
        guard let p = environment["RUSH_TEXAREA"], !p.isEmpty else { return nil }
        path = p
        skipFrames = Int(environment["RUSH_TEXAREA_FROM"] ?? "") ?? 0
        wide = Float(environment["RUSH_TEXAREA_WIDE"] ?? "").map { max(1, $0) } ?? 1
        skipKeys = Set((environment["RUSH_TEXAREA_SKIP"] ?? "").split(separator: ",").compactMap { UInt64($0, radix: 16) })
        imageDir = environment["RUSH_TEXAREA_IMAGES"].flatMap { $0.isEmpty ? nil : $0 }
        if let d = imageDir { try? FileManager.default.createDirectory(atPath: d, withIntermediateDirectories: true) }
    }

    func saveImage(_ key: UInt64, _ i: Int, frame: RHLEFrame) {
        let info = frame.textures[i]
        guard let dir = imageDir, info.w > 0, info.h > 0, let px = frame.decodedPixels(i), px.count >= info.w * info.h * 4,
              let provider = CGDataProvider(data: px as CFData),
              let img = CGImage(width: info.w, height: info.h, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: info.w * 4,
                                space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
                                provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent) else { return }
        let url = URL(fileURLWithPath: dir).appendingPathComponent(String(format: "%016llX.png", key)) as CFURL
        guard let dest = CGImageDestinationCreateWithURL(url, "public.png" as CFString, 1, nil) else { return }
        CGImageDestinationAddImage(dest, img, nil)
        CGImageDestinationFinalize(dest)
    }

    func beginFrame() {
        for i in 0..<depth.count { depth[i] = .greatestFiniteMagnitude; owner[i] = -1 }
        frameKeys.removeAll(keepingCapacity: true)
        frameKeyIndex.removeAll(keepingCapacity: true)
    }

    /// One submitted triangle draw: its vertices (40-byte records, clip-space f32 pos[4] first) in `vertexData`.
    func add(_ d: RHLEDraw, frame: RHLEFrame, vertexData: Data, depthCompare: Bool, depthUpdate: Bool) {
        guard counting, d.kind == 0, d.n >= 3 else { return }
        var key = RHLETextureArea.untextured
        let tile = (d.texTile >= 0 && d.texTile < d.tex.count && d.tex[d.texTile] >= 0) ? d.texTile : 0
        if d.texOn, tile < d.tex.count, d.tex[tile] >= 0 {
            let info = frame.textures[d.tex[tile]]
            key = info.key
            if sizes[key] == nil { saveImage(key, d.tex[tile], frame: frame) }
            sizes[key] = (info.w, info.h)
        }
        if skipKeys.contains(key) { return }
        let id: Int32
        if let i = frameKeyIndex[key] { id = i } else {
            id = Int32(frameKeys.count); frameKeys.append(key); frameKeyIndex[key] = id
        }
        let W = Float(RHLETextureArea.gridW), H = Float(RHLETextureArea.gridH)
        var cellsDrawn = 0
        vertexData.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            func vertex(_ i: Int) -> SIMD3<Float>? {
                let o = (d.first + i) * 40
                guard o + 16 <= raw.count else { return nil }
                let x = raw.loadUnaligned(fromByteOffset: o, as: Float.self), y = raw.loadUnaligned(fromByteOffset: o + 4, as: Float.self)
                let z = raw.loadUnaligned(fromByteOffset: o + 8, as: Float.self), w = raw.loadUnaligned(fromByteOffset: o + 12, as: Float.self)
                guard w > 1e-6 else { return nil }
                return SIMD3((x / w / wide * 0.5 + 0.5) * W, (0.5 - y / w * 0.5) * H, z / w)
            }
            var t = 0
            while t + 2 < d.n {
                defer { t += 3 }
                guard let a = vertex(t), let b = vertex(t + 1), let c = vertex(t + 2) else { continue }
                let area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)
                if abs(area) < 1e-9 { continue }
                let x0 = max(0, Int(min(a.x, b.x, c.x).rounded(.down))), x1 = min(RHLETextureArea.gridW - 1, Int(max(a.x, b.x, c.x).rounded(.up)))
                let y0 = max(0, Int(min(a.y, b.y, c.y).rounded(.down))), y1 = min(RHLETextureArea.gridH - 1, Int(max(a.y, b.y, c.y).rounded(.up)))
                if x0 > x1 || y0 > y1 { continue }
                let inv = 1 / area
                for py in y0...y1 {
                    let fy = Float(py) + 0.5
                    for px in x0...x1 {
                        let fx = Float(px) + 0.5
                        let w0 = ((b.x - fx) * (c.y - fy) - (c.x - fx) * (b.y - fy)) * inv
                        let w1 = ((c.x - fx) * (a.y - fy) - (a.x - fx) * (c.y - fy)) * inv
                        let w2 = 1 - w0 - w1
                        if w0 < 0 || w1 < 0 || w2 < 0 { continue }
                        let z = w0 * a.z + w1 * b.z + w2 * c.z
                        let i = py * RHLETextureArea.gridW + px
                        if depthCompare && z > depth[i] { continue }
                        cellsDrawn += 1
                        owner[i] = id
                        if depthUpdate { depth[i] = z }
                    }
                }
            }
        }
        drawn[key, default: 0] += cellsDrawn
    }

    func endFrame() {
        guard counting else { framesSkipped += 1; return }
        guard !frameKeys.isEmpty else { return }
        frames += 1
        var counts = [Int](repeating: 0, count: frameKeys.count)
        for o in owner where o >= 0 { counts[Int(o)] += 1 }
        for (i, k) in frameKeys.enumerated() {
            visible[k, default: 0] += counts[i]
            framesSeen[k, default: 0] += 1
        }
        writeGrid()   // every frame: the last one is the screenshot's
        if frames % 30 == 0 { write() }
    }

    /// <path>.grid<n % 8>: counted frame n's visible key per cell (GRID_H lines of GRID_W keys, top row first), to tell which
    /// texture fills a place in a screenshot.
    func writeGrid() {
        var s = ""
        for y in 0..<RHLETextureArea.gridH {
            s += (0..<RHLETextureArea.gridW).map { x -> String in
                let o = owner[y * RHLETextureArea.gridW + x]
                return o < 0 ? "-" : String(format: "%016llX", frameKeys[Int(o)])
            }.joined(separator: " ") + "\n"
        }
        try? s.write(toFile: path + ".grid\(frames % 8)", atomically: true, encoding: .utf8)
    }

    func write() {
        var s = "# frames \(frames) cells_per_frame \(RHLETextureArea.gridW * RHLETextureArea.gridH)\nkey\tvisible\tdrawn\tframes\tw\th\n"
        for (k, v) in visible.sorted(by: { $0.value != $1.value ? $0.value > $1.value : $0.key < $1.key }) {
            let (w, h) = sizes[k] ?? (0, 0)
            s += String(format: "%016llX\t%d\t%d\t%d\t%d\t%d\n", k, v, drawn[k] ?? 0, framesSeen[k] ?? 0, w, h)
        }
        try? s.write(toFile: path, atomically: true, encoding: .utf8)
    }
}
