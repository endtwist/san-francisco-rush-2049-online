import Foundation
import AppKit

// MARK: - ROM bitmap font (extracted from RDRAM)
//
// The game's fonts are 4-bit intensity atlases, 96 texels wide, two banks
// per font (big + small), with per-glyph box metrics (bank, x0, y0, x1, y1)
// in 12-byte tables (0x80284E60 big, 0x80286EC0 small). Text is drawn by the
// RDP as color = texel x PRIM, alpha = texel, so the glyph intensity scales
// the text color — reproduced here by drawing the glyph pixels in the given
// color with intensity as alpha.

final class ROMFont {
    struct Metrics: Codable {
        let bank: Int
        let x0: Int
        let y0: Int
        let x1: Int
        let y1: Int
        var w: Int { x1 - x0 + 1 }   // the box is inclusive: x0...x1, y0...y1
        var h: Int { y1 - y0 + 1 }
    }

    static let shared = ROMFont()

    private var banksBig: [[UInt8]] = []      // bank -> pixels (96 wide)
    private var banksSmall: [[UInt8]] = []
    private var big: [Int: Metrics] = [:]
    private var small: [Int: Metrics] = [:]
    private(set) var loaded = false

    private let W = 96

    func loadIfNeeded() {
        guard !loaded else { return }
        func loadBitmap(_ name: String) -> [UInt8]? {
            guard let img = loadPNG(name) else { return nil }
            return img
        }
        func loadMetrics(_ name: String) -> [Int: Metrics]? {
            guard let url = ResourceFolder.file("ui", "\(name).json"),
                  let data = try? Data(contentsOf: url),
                  let obj = try? JSONDecoder().decode([String: [String: Metrics]].self, from: data) else { return nil }
            var out: [Int: Metrics] = [:]
            for (k, v) in obj["big"] ?? [:] { out[Int(k) ?? 0] = v }
            return out
        }
        func loadMetrics2(_ name: String) -> [Int: Metrics]? {
            guard let url = ResourceFolder.file("ui", "\(name).json"),
                  let data = try? Data(contentsOf: url),
                  let obj = try? JSONDecoder().decode([String: [String: Metrics]].self, from: data) else { return nil }
            var out: [Int: Metrics] = [:]
            for (k, v) in obj["small"] ?? [:] { out[Int(k) ?? 0] = v }
            return out
        }
        banksBig = [loadBitmap("font_big0"), loadBitmap("font_big1")].compactMap { $0 }
        banksSmall = [loadBitmap("font_small0"), loadBitmap("font_small1")].compactMap { $0 }
        if let m = loadMetrics("font_metrics") { big = m }
        if let m = loadMetrics2("font_metrics") { small = m }
        loaded = !big.isEmpty
        if loaded {
            FileHandle.standardError.write(Data("[font] ROM font loaded: big \(big.count) glyphs, small \(small.count) glyphs\n".utf8))
        }
    }

    /// Load a grayscale (alpha) PNG into a pixel array (96 wide).
    private func loadPNG(_ name: String) -> [UInt8]? {
        guard let url = ResourceFolder.file("ui", "\(name).png"),
              let img = NSImage(contentsOf: url),
              let tiff = img.tiffRepresentation,
              let rep = NSBitmapImageRep(data: tiff) else { return nil }
        let w = rep.pixelsWide, h = rep.pixelsHigh
        guard w > 0, h > 0 else { return nil }
        var out = [UInt8](repeating: 0, count: w * h)
        for y in 0..<h {
            for x in 0..<w {
                guard let c = rep.colorAt(x: x, y: y) else { continue }
                // grayscale PNG: the glyph intensity is the white channel
                out[y * w + x] = UInt8(max(0, min(255, round(c.whiteComponent * 255))))
            }
        }
        return out
    }

    func metrics(for char: Character, small: Bool) -> Metrics? {
        guard let ascii = char.asciiValue else { return nil }
        return (small ? self.small : self.big)[Int(ascii)]
    }

    /// Measure a string in font pixels (unscaled).
    func width(of s: String, small: Bool) -> CGFloat {
        var total: CGFloat = 0
        for ch in s {
            guard let m = metrics(for: ch, small: small) else { total += small ? 6 : 8; continue }
            total += CGFloat(m.w + (small ? 0 : 1))
        }
        return total
    }

    func glyphHeight(small: Bool) -> CGFloat {
        if let m = metrics(for: "A", small: small) { return CGFloat(m.h) }
        return small ? 12 : 15
    }

    // MARK: - glyph mask cache (RDP semantics: color = texel x PRIM, alpha = texel)

    private var maskCache: [String: CGImage] = [:]

    private func mask(for ascii: Int, small: Bool) -> CGImage? {
        let key = "\(small ? "s" : "b")\(ascii)"
        if let m = maskCache[key] { return m }
        let table = small ? self.small : self.big
        guard let met = table[ascii] else { return nil }
        let bank = small ? banksSmall : banksBig
        guard met.bank < bank.count else { return nil }
        let pixels = bank[met.bank]
        let bankH = pixels.count / W
        var alpha = [UInt8](repeating: 0, count: met.w * met.h)
        for gy in 0..<met.h {
            for gx in 0..<met.w {
                let px = met.x0 + gx, py = met.y0 + gy
                guard px < W, py < bankH else { continue }
                // store flipped for CG (origin bottom-left)
                alpha[gy * met.w + gx] = pixels[py * W + px] * 17
            }
        }
        let cs = CGColorSpaceCreateDeviceGray()
        guard let img = alpha.withUnsafeBytes({
            CGImage(width: met.w, height: met.h, bitsPerComponent: 8, bitsPerPixel: 8,
                    bytesPerRow: met.w, space: cs,
                    bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
                    provider: CGDataProvider(data: Data($0) as CFData)!,
                    decode: nil, shouldInterpolate: false, intent: .defaultIntent)
        }) else { return nil }
        maskCache[key] = img
        return img
    }

    /// Draw a string with the ROM font via glyph masks (fast path).
    @discardableResult
    func draw(_ s: String, at point: CGPoint, color: NSColor,
              small: Bool = false, scale: CGFloat, in ctx: CGContext) -> CGFloat {
        loadIfNeeded()
        guard loaded else { return 0 }
        var penX = point.x
        for ch in s {
            guard let ascii = ch.asciiValue else { continue }
            if let m = (small ? self.small : self.big)[Int(ascii)], let img = mask(for: Int(ascii), small: small) {
                let r = CGRect(x: penX, y: point.y,
                               width: CGFloat(img.width) * scale,
                               height: CGFloat(img.height) * scale)
                ctx.saveGState()
                ctx.clip(to: r, mask: img)
                ctx.setFillColor(color.cgColor)
                ctx.fill(r)
                ctx.restoreGState()
                penX += CGFloat(m.w + (small ? 0 : 1)) * scale
            } else {
                penX += (small ? 7 : 9) * scale
            }
        }
        return penX - point.x
    }
}
