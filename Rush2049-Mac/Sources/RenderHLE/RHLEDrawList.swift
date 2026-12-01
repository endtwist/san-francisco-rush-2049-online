// RenderHLE — frame model (references/display-lists-and-textures.md, "app API").
//
// The renderer consumes one interpreted frame as an `RHLEFrame`: the
// normalized draw list the gamecore F3DEX2 interpreter (game/render)
// produced. The seam between gamecore (C) and Swift is ONE contiguous blob,
// the "RDLF" v1 packed frame written by `rdl_pack_frame()` (layout:
// game/render/rdl_pack.c). The app passes the blob's bytes; nothing here
// imports C headers, parses JSON or touches the file system.
//
//   let frame = try RHLEFrame(packed: bytes)        // from rdl_pack_frame
//   let frame = try RHLEFrame(directory: url)        // tools: <dir>/frame.rdlf
//
// All type names carry the RHLE prefix so they cannot collide with app types
// when SwiftPM compiles this directory into the app target.

import Foundation
import CoreGraphics
import ImageIO
import simd

public struct RHLETile {
    public var fmt, siz, pal, cms, cmt, masks, maskt, shifts, shiftt: Int
    public var line, tmem, uls, ult, lrs, lrt: Int
}

public struct RHLEDraw {
    public var kind: Int            // 0 tris, 1 texrect, 2 fillrect
    public var first: Int           // first vertex
    public var n: Int               // vertex count (3 per triangle)
    public var ntiles: Int
    public var texOn: Bool
    public var texTile: Int
    public var texLevel: Int
    public var dlAddr: UInt32
    public var geomBits: UInt32
    public var omH: UInt32
    public var omL: UInt32
    public var combW0: UInt32
    public var combW1: UInt32
    public var prim: SIMD4<UInt8>
    public var env: SIMD4<UInt8>
    public var fogc: SIMD4<UInt8>
    public var blendc: SIMD4<UInt8>
    public var fillColor: UInt32
    public var primLod: Int
    public var primZ: Int
    public var scissor: SIMD4<Int32>  // ulx uly lrx lry, 10.2
    public var cimgAddr: UInt32
    public var zimgAddr: UInt32
    public var cimgW: Int
    public var texScale: SIMD2<Float>
    public var object: UInt32
    public var objectIndex: Int     // RHLEFrame.objects, -1 none
    public var lod: Int
    public var call: Int            // RHLEFrame.calls, -1 none
    public var tex: [Int]           // RHLEFrame.textures index per sampled tile, -1 none
    public var tiles: [RHLETile]
}

public struct RHLETextureInfo {
    public var key: UInt64          // references/display-lists-and-textures.md texture key (tools/content/texkey.c)
    public var keyHex: String { String(format: "%016llX", key) }
    public var w: Int, h: Int
    public var fmt: Int, siz: Int
    public var modeS: Int, modeT: Int   // 0 wrap, 1 mirror, 2 clamp (references/display-lists-and-textures.md effective mode)
    public var tlut: Int
    public var ok: Bool
    public var src: UInt32, tlutSrc: UInt32, riceCRC: UInt32
    public var uses: Int
    var pixelOffset: Int, pixelBytes: Int
}

public struct RHLEObject {
    public var name: String         // OBJS object name (model record +0x00)
    public var entry: UInt32        // model record address
    public var draws: Int
    public var fromDriver: Bool     // identity from a decompiled draw driver (vs OBHD scan)
    public var lodStreams: [UInt32]
    /// RDL_OBJSRC_*: 1 OBHD scan (scaffolding), 2 draw-driver tables,
    /// 3 emission time (the G_DLs the decompiled scene driver emitted; references/display-lists-and-textures.md)
    public var source: UInt8 = 0
    public var fromEmission: Bool { source == 3 }
}

/// One G_DL into an identified object stream with the RSP state the game set
/// up for it (what a GLB substitute is drawn with).
public struct RHLEObjCall {
    public var objectIndex: Int
    public var lod: Int
    public var stream: UInt32
    public var firstDraw: Int
    public var drawCount: Int
    public var mv: simd_float4x4    // row-vector convention: rows = N64 rows
    public var proj: simd_float4x4
    public var vpScale: SIMD4<Int16>, vpTrans: SIMD4<Int16>
    public var fogMul: Float, fogOfs: Float
    public var geom: UInt32
    public var nlights: Int
    public var lightCol: [SIMD3<Float>]   // nlights lights, then ambient
    public var lightDir: [SIMD3<Float>]
    /// TLUT entries 32, 64, 96 at the call (RGBA5551): for a car body, the primary, second and third colours of its paint palette
    public var paintColor: UInt16 = 0
    public var paintColor2: UInt16 = 0, paintColor3: UInt16 = 0
}

public enum RHLEFrameError: Error { case badMagic, badVersion, truncated, io(String) }

public final class RHLEFrame {
    public let fbW: Int, fbH: Int
    public let dlStart: UInt32
    public let errors: Int
    public let draws: [RHLEDraw]
    public let textures: [RHLETextureInfo]
    public let objects: [RHLEObject]
    public let calls: [RHLEObjCall]
    public let vertexCount: Int
    /// Raw 40-byte vertex records (f32 pos[4], f32 st[2], f32 world[3], u8 rgba[4]).
    public let vertexData: Data
    /// The views the frame was drawn with (the host's gcb_hle_snapshot_views): each view's eye in game units, in the order the frame draws
    /// the views; the frame's world positions are (position - eye) * 16, x negated unless `mirrored`. Empty: not known.
    public var viewEyes: [SIMD3<Float>] = []
    public var mirrored = false
    let blob: Data
    let pixelBase: Int

    public static let vertexStride = 40

    /// Parse an "RDLF" v1 blob (rdl_pack_frame). The bytes are copied once.
    public init(packed bytes: Data) throws {
        let b = bytes
        blob = b
        guard b.count >= 96 else { throw RHLEFrameError.truncated }
        func u8(_ o: Int) -> UInt8 { b[b.startIndex + o] }
        func u16(_ o: Int) -> UInt16 { UInt16(u8(o)) | UInt16(u8(o + 1)) << 8 }
        func s16(_ o: Int) -> Int16 { Int16(bitPattern: u16(o)) }
        func u32(_ o: Int) -> UInt32 { UInt32(u16(o)) | UInt32(u16(o + 2)) << 16 }
        func s32(_ o: Int) -> Int { Int(Int32(bitPattern: u32(o))) }
        func f32(_ o: Int) -> Float { Float(bitPattern: u32(o)) }
        guard u8(0) == 0x52, u8(1) == 0x44, u8(2) == 0x4C, u8(3) == 0x46 else { throw RHLEFrameError.badMagic }
        guard u32(4) == 1 else { throw RHLEFrameError.badVersion }
        guard Int(u32(88)) <= b.count else { throw RHLEFrameError.truncated }
        fbW = Int(u16(12)); fbH = Int(u16(14))
        let nv = Int(u32(16)), nd = Int(u32(20)), nt = Int(u32(24)), no = Int(u32(28)), nc = Int(u32(32))
        let oV = Int(u32(52)), oD = Int(u32(56)), oT = Int(u32(60)), oO = Int(u32(64)), oC = Int(u32(68))
        pixelBase = Int(u32(72))
        dlStart = u32(76); errors = Int(u32(80))
        vertexCount = nv
        vertexData = b.subdata(in: (b.startIndex + oV)..<(b.startIndex + oV + nv * 40))

        var ds: [RHLEDraw] = []
        ds.reserveCapacity(nd)
        for i in 0..<nd {
            let p = oD + i * 336
            let ntl = Int(u8(p + 1))
            var tiles: [RHLETile] = []
            var tex: [Int] = []
            for k in 0..<ntl {
                let t = p + 144 + 24 * k
                tiles.append(RHLETile(fmt: Int(u8(t)), siz: Int(u8(t + 1)), pal: Int(u8(t + 2)), cms: Int(u8(t + 3)),
                                      cmt: Int(u8(t + 4)), masks: Int(u8(t + 5)), maskt: Int(u8(t + 6)),
                                      shifts: Int(u8(t + 7)), shiftt: Int(u8(t + 8)), line: Int(u16(t + 10)),
                                      tmem: Int(u16(t + 12)), uls: Int(u16(t + 14)), ult: Int(u16(t + 16)),
                                      lrs: Int(u16(t + 18)), lrt: Int(u16(t + 20))))
                tex.append(s32(p + 112 + 4 * k))
            }
            func c4(_ o: Int) -> SIMD4<UInt8> { SIMD4(u8(o), u8(o + 1), u8(o + 2), u8(o + 3)) }
            ds.append(RHLEDraw(kind: Int(u8(p)), first: Int(u32(p + 8)), n: Int(u32(p + 12)), ntiles: ntl,
                               texOn: u8(p + 2) != 0, texTile: Int(u8(p + 3)), texLevel: Int(u8(p + 4)),
                               dlAddr: u32(p + 16), geomBits: u32(p + 20), omH: u32(p + 24), omL: u32(p + 28),
                               combW0: u32(p + 32), combW1: u32(p + 36), prim: c4(p + 40), env: c4(p + 44),
                               fogc: c4(p + 48), blendc: c4(p + 52), fillColor: u32(p + 56), primLod: Int(u8(p + 60)),
                               primZ: Int(u16(p + 62)),
                               scissor: SIMD4(Int32(u16(p + 68)), Int32(u16(p + 70)), Int32(u16(p + 72)), Int32(u16(p + 74))),
                               cimgAddr: u32(p + 76), zimgAddr: u32(p + 80), cimgW: Int(u16(p + 66)),
                               texScale: SIMD2(f32(p + 84), f32(p + 88)), object: u32(p + 96),
                               objectIndex: s32(p + 100), lod: s32(p + 104), call: s32(p + 108), tex: tex, tiles: tiles))
        }
        draws = ds
        var ts: [RHLETextureInfo] = []
        for i in 0..<nt {
            let p = oT + i * 48
            ts.append(RHLETextureInfo(key: UInt64(u32(p)) | UInt64(u32(p + 4)) << 32, w: Int(u16(p + 8)), h: Int(u16(p + 10)),
                                      fmt: Int(u8(p + 12)), siz: Int(u8(p + 13)), modeS: Int(u8(p + 14)), modeT: Int(u8(p + 15)),
                                      tlut: Int(u8(p + 16)), ok: u8(p + 17) != 0, src: u32(p + 20), tlutSrc: u32(p + 24),
                                      riceCRC: u32(p + 28), uses: Int(u32(p + 32)), pixelOffset: Int(u32(p + 36)),
                                      pixelBytes: Int(u32(p + 40))))
        }
        textures = ts
        var os: [RHLEObject] = []
        for i in 0..<no {
            let p = oO + i * 96
            var name = ""
            for k in 0..<16 { let ch = u8(p + k); if ch == 0 { break }; name.append(Character(UnicodeScalar(ch))) }
            let nl = Int(u8(p + 25))
            os.append(RHLEObject(name: name, entry: u32(p + 16), draws: Int(u32(p + 20)), fromDriver: u8(p + 24) >= 2,
                                 lodStreams: (0..<nl).map { u32(p + 28 + 4 * $0) }, source: u8(p + 24)))
        }
        objects = os
        var cs: [RHLEObjCall] = []
        for i in 0..<nc {
            let p = oC + i * 288
            func m4(_ o: Int) -> simd_float4x4 {
                // stored row-major (N64 row vectors); simd columns = N64 rows so that
                // simd matrix * column vector == N64 row vector * matrix^T ... see RHLERenderer.mvpRows
                var cols: [SIMD4<Float>] = []
                for r in 0..<4 { cols.append(SIMD4(f32(o + 16 * r), f32(o + 16 * r + 4), f32(o + 16 * r + 8), f32(o + 16 * r + 12))) }
                return simd_float4x4(cols[0], cols[1], cols[2], cols[3])
            }
            let nl = Int(u8(p + 180))
            var lc: [SIMD3<Float>] = [], ld: [SIMD3<Float>] = []
            for l in 0..<3 {
                lc.append(SIMD3(f32(p + 184 + 12 * l), f32(p + 188 + 12 * l), f32(p + 192 + 12 * l)))
                ld.append(SIMD3(f32(p + 220 + 12 * l), f32(p + 224 + 12 * l), f32(p + 228 + 12 * l)))
            }
            cs.append(RHLEObjCall(objectIndex: s32(p), lod: s32(p + 4), stream: u32(p + 8), firstDraw: Int(u32(p + 16)),
                                  drawCount: Int(u32(p + 20)), mv: m4(p + 24), proj: m4(p + 88),
                                  vpScale: SIMD4(s16(p + 152), s16(p + 154), s16(p + 156), s16(p + 158)),
                                  vpTrans: SIMD4(s16(p + 160), s16(p + 162), s16(p + 164), s16(p + 166)),
                                  fogMul: f32(p + 168), fogOfs: f32(p + 172), geom: u32(p + 176), nlights: nl,
                                  lightCol: lc, lightDir: ld, paintColor: u16(p + 182), paintColor2: u16(p + 280), paintColor3: u16(p + 282)))
        }
        calls = cs
    }

    /// Tools: `<directory>/frame.rdlf` (rdl_dump --pack).
    public convenience init(directory: URL) throws {
        let url = directory.appendingPathComponent("frame.rdlf")
        guard let d = try? Data(contentsOf: url) else { throw RHLEFrameError.io(url.path) }
        try self.init(packed: d)
    }

    /// Decoded RGBA8 pixels of texture-table entry `i` (from TMEM, references/display-lists-and-textures.md).
    public func decodedPixels(_ i: Int) -> Data? {
        guard i >= 0, i < textures.count, textures[i].pixelBytes > 0 else { return nil }
        let t = textures[i]
        let s = blob.startIndex + pixelBase + t.pixelOffset
        return blob.subdata(in: s..<(s + t.pixelBytes))
    }

    public func objectName(ofDraw d: RHLEDraw) -> String {
        d.objectIndex >= 0 && d.objectIndex < objects.count ? objects[d.objectIndex].name : ""
    }
}

/// Phase-1 name kept for the tools: a frame directory.
public typealias RHLEDrawList = RHLEFrame

// MARK: PNG helpers (tools + resources folder)

public enum RHLEImage {
    /// PNG -> straight-alpha RGBA8.
    public static func loadPNG(_ url: URL) -> (w: Int, h: Int, rgba: [UInt8])? {
        guard let src = CGImageSourceCreateWithURL(url as CFURL, nil) else { return nil }
        return decode(src)
    }
    public static func loadPNG(data: Data) -> (w: Int, h: Int, rgba: [UInt8])? {
        guard let src = CGImageSourceCreateWithData(data as CFData, nil) else { return nil }
        return decode(src)
    }
    static func decode(_ src: CGImageSource) -> (w: Int, h: Int, rgba: [UInt8])? {
        guard let img = CGImageSourceCreateImageAtIndex(src, 0, nil) else { return nil }
        let w = img.width, h = img.height
        // Exact path: 8-bit RGBA / RGB / gray(+alpha) PNG data, straight alpha, no colour management.
        // (Drawing through CGContext premultiplies and loses low-alpha texels.) A palette PNG without transparency comes as one
        // index byte per texel (an indexed colour space): drawn below. With transparency ImageIO expands it to straight RGBA.
        if img.bitsPerComponent == 8, img.colorSpace?.model != .indexed, let cf = img.dataProvider?.data, let p = CFDataGetBytePtr(cf) {
            let bpp = img.bitsPerPixel / 8, row = img.bytesPerRow
            let ai = img.alphaInfo
            let order = img.bitmapInfo.intersection(.byteOrderMask)
            let plainOrder = order == [] || order == .byteOrderDefault || (order == .byteOrder32Big && bpp == 4)
            if plainOrder && (bpp == 4 && (ai == .last || ai == .noneSkipLast) || bpp == 3 || bpp == 2 && ai == .last || bpp == 1) {
                var out = [UInt8](repeating: 255, count: w * h * 4)
                for y in 0..<h {
                    for x in 0..<w {
                        let s = p + y * row + x * bpp, o = (y * w + x) * 4
                        switch bpp {
                        case 4: out[o] = s[0]; out[o + 1] = s[1]; out[o + 2] = s[2]; out[o + 3] = ai == .last ? s[3] : 255
                        case 3: out[o] = s[0]; out[o + 1] = s[1]; out[o + 2] = s[2]
                        case 2: out[o] = s[0]; out[o + 1] = s[0]; out[o + 2] = s[0]; out[o + 3] = s[1]
                        default: out[o] = s[0]; out[o + 1] = s[0]; out[o + 2] = s[0]
                        }
                    }
                }
                return (w, h, out)
            }
        }
        var buf = [UInt8](repeating: 0, count: w * h * 4)
        let ok: Bool = buf.withUnsafeMutableBytes { p in
            guard let ctx = CGContext(data: p.baseAddress, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4,
                                      space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                      bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue) else { return false }
            ctx.setBlendMode(.copy)
            ctx.draw(img, in: CGRect(x: 0, y: 0, width: w, height: h))
            return true
        }
        guard ok else { return nil }
        // un-premultiply (CoreGraphics only offers premultiplied RGBA8)
        for i in stride(from: 0, to: buf.count, by: 4) {
            let a = Int(buf[i + 3])
            if a > 0 && a < 255 {
                for k in 0..<3 { buf[i + k] = UInt8(min(255, (Int(buf[i + k]) * 255 + a / 2) / a)) }
            }
        }
        return (w, h, buf)
    }

    public static func writePNG(_ url: URL, w: Int, h: Int, rgba: [UInt8]) -> Bool {
        var data = rgba
        guard let ctx = data.withUnsafeMutableBytes({ p -> CGContext? in
            CGContext(data: p.baseAddress, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4,
                      space: CGColorSpace(name: CGColorSpace.sRGB)!,
                      bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)
        }), let img = ctx.makeImage(),
              let dst = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil) else { return false }
        CGImageDestinationAddImage(dst, img, nil)
        return CGImageDestinationFinalize(dst)
    }
}
