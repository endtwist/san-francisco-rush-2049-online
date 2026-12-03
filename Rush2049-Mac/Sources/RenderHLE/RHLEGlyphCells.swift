// RenderHLE — glyph cells: font glyphs drawn at their replacement's own size.
//
// The game draws a glyph as a texture rectangle over its box in the font page (game/frontend/text_glyphs_emit.c), and
// the N64 pages pack the boxes edge to edge. A replacement font page (tools/remaster/fonts.py) can hold each glyph in a
// cell of its own below the page layout, larger than the box where the replacement glyph is, and list the cells in
// textures/glyph_boxes.json:
//
//   {"<KEY>": {"scale": 8, "glyphs": [[x0, y0, x1, y1, u0, v0, u1, v1, left, top, right, bottom], ...]}, ...}
//
//   x0 y0 x1 y1                the glyph box in the N64 page (texels, inclusive)
//   u0 v0 u1 v1                its cell in the replacement image, in N64 texel units (image texels / scale, end exclusive)
//   left top right bottom      how far the cell runs past the box on each side (N64 texels)
//
// A page with "msdf": 1 or 2 is a distance field (tools/remaster/font_vectors.py) standing for an I4 or IA8 page: every texel
// holds the multi-channel signed distance to the glyph outlines, and the shader (sample_tile, told by tsize.w = 1 + msdf)
// makes the texel the page's format would hold for the coverage at each screen pixel.
//
// A texture rectangle whose texture has glyph cells and that samples exactly one glyph box (s from x0 to x1 + 1, t from
// y0 to y1 + 1, not mirrored or rotated) is drawn from the cell instead: its texture rectangle becomes the cell and its
// screen rectangle grows by the same amount on each side, so the glyph keeps the replacement's size and may overhang its
// box. Positions and advances stay the game's. Any other rectangle on the page samples the page layout, whose texel
// coordinates are unchanged: the image is sampled as (width / scale) x (height / scale) N64 texels (sampleSize).
//
// View only: the frame's vertices are copied, never changed, and with no glyph_boxes.json nothing is.

import Foundation

public struct RHLEGlyphCell {
    public var u0: Float, v0: Float, u1: Float, v1: Float
    public var left: Float, top: Float, right: Float, bottom: Float
}

/// The glyph cells of one replacement font page.
public struct RHLEGlyphPage {
    /// Replacement texels per N64 texel.
    public let scale: Float
    let cells: [UInt64: RHLEGlyphCell]
    /// 0: a coverage page; 1 / 2: a distance-field page standing for an I4 / IA8 page.
    public var msdf: Int = 0

    static func boxKey(_ x0: Int, _ y0: Int, _ x1: Int, _ y1: Int) -> UInt64 {
        UInt64(UInt16(truncatingIfNeeded: x0)) | UInt64(UInt16(truncatingIfNeeded: y0)) << 16
            | UInt64(UInt16(truncatingIfNeeded: x1)) << 32 | UInt64(UInt16(truncatingIfNeeded: y1)) << 48
    }

    public func cell(x0: Int, y0: Int, x1: Int, y1: Int) -> RHLEGlyphCell? { cells[RHLEGlyphPage.boxKey(x0, y0, x1, y1)] }

    /// The size, in N64 texels, the shader divides by to sample a replacement image of `width` x `height` texels.
    public func sampleSize(width: Int, height: Int) -> (Float, Float) { (Float(width) / scale, Float(height) / scale) }

    /// textures/glyph_boxes.json of a folder: texture key -> its glyph cells ([:] when the file is missing or malformed).
    static func load(_ url: URL) -> [UInt64: RHLEGlyphPage] {
        guard let d = try? Data(contentsOf: url),
              let obj = try? JSONSerialization.jsonObject(with: d) as? [String: Any] else { return [:] }
        var pages: [UInt64: RHLEGlyphPage] = [:]
        for (k, v) in obj {
            guard let key = UInt64(k, radix: 16), let page = v as? [String: Any],
                  let scale = (page["scale"] as? NSNumber)?.floatValue, scale > 0,
                  let glyphs = page["glyphs"] as? [[NSNumber]] else { continue }
            var cells: [UInt64: RHLEGlyphCell] = [:]
            for g in glyphs where g.count == 12 {
                let f = g.map { $0.floatValue }
                cells[boxKey(g[0].intValue, g[1].intValue, g[2].intValue, g[3].intValue)] =
                    RHLEGlyphCell(u0: f[4], v0: f[5], u1: f[6], v1: f[7], left: f[8], top: f[9], right: f[10], bottom: f[11])
            }
            let msdf = (page["msdf"] as? NSNumber)?.intValue ?? 0
            pages[key] = RHLEGlyphPage(scale: scale, cells: cells, msdf: msdf == 1 || msdf == 2 ? msdf : 0)
        }
        return pages
    }
}

enum RHLEGlyphCells {
    /// Float offsets in a 40-byte RDLF vertex (RHLEFrame.vertexData).
    static let floatsPerVertex = RHLEFrame.vertexStride / 4
    static let posX = 0, posY = 1, s = 4, t = 5, worldX = 6, worldY = 7
    /// st values are 10.5 fixed point and whole steps for glyphs: this is far below any difference that matters.
    static let epsilon: Float = 1.0 / 256

    /// `vertices` (the frame's layout) with every texture rectangle that samples exactly a glyph box of a page with glyph
    /// cells (`page(key)`) drawn from its cell; nil when no rectangle is.
    static func fitted(_ frame: RHLEFrame, vertices: Data, page: (UInt64) -> RHLEGlyphPage?) -> Data? {
        var out: Data?
        var pageOf: [Int: RHLEGlyphPage?] = [:]   // frame texture index -> its glyph cells
        for d in frame.draws where d.kind == 1 && d.n >= 6 && d.n % 6 == 0 && !d.tex.isEmpty && d.tex[0] >= 0 {
            guard d.tiles.first.map({ $0.uls == 0 && $0.ult == 0 }) ?? false,
                  d.first + d.n <= vertices.count / RHLEFrame.vertexStride else { continue }
            let ti = d.tex[0]
            if pageOf[ti] == nil { pageOf[ti] = .some(ti < frame.textures.count ? page(frame.textures[ti].key) : nil) }
            guard let glyphs = pageOf[ti]! else { continue }
            // bilinear rectangles sample half a texel on (the shader's N64 texel centres): the cell is placed the same way
            let cyc = Int((d.omH >> 20) & 3)
            let half: Float = ((d.omH >> 12) & 3) == 2 && cyc != 2 ? 0.5 : 0
            if out == nil { out = vertices }
            out!.withUnsafeMutableBytes { raw in
                let v = raw.bindMemory(to: Float.self)
                for rect in stride(from: d.first, to: d.first + d.n, by: 6) {
                    fit(v, rect * floatsPerVertex, glyphs, half)
                }
            }
        }
        return out
    }

    /// One rectangle (6 vertices from float offset `base`, corners 0 1 2 / 0 2 3 as rdl_interp.c emit_rect writes them).
    static func fit(_ v: UnsafeMutableBufferPointer<Float>, _ base: Int, _ glyphs: RHLEGlyphPage, _ half: Float) {
        func at(_ k: Int, _ field: Int) -> Float { v[base + k * floatsPerVertex + field] }
        let s0 = at(0, s), t0 = at(0, t), s1 = at(1, s), t1 = at(2, t)
        // not mirrored or rotated: corner 1 is (s1, t0), corner 3 (vertex 5) is (s0, t1)
        guard s1 > s0, t1 > t0, abs(at(1, t) - t0) < epsilon, abs(at(5, s) - s0) < epsilon, abs(at(5, t) - t1) < epsilon
        else { return }
        let x0 = s0.rounded(), y0 = t0.rounded(), x1 = s1.rounded() - 1, y1 = t1.rounded() - 1
        guard abs(s0 - x0) < epsilon, abs(t0 - y0) < epsilon, abs(s1 - x1 - 1) < epsilon, abs(t1 - y1 - 1) < epsilon,
              let c = glyphs.cell(x0: Int(x0), y0: Int(y0), x1: Int(x1), y1: Int(y1)) else { return }
        // screen units per texel along s and t, in clip space and in framebuffer pixels
        let posPerS = (at(1, posX) - at(0, posX)) / (s1 - s0), worldPerS = (at(1, worldX) - at(0, worldX)) / (s1 - s0)
        let posPerT = (at(2, posY) - at(0, posY)) / (t1 - t0), worldPerT = (at(2, worldY) - at(0, worldY)) / (t1 - t0)
        for k in 0..<6 {
            let o = base + k * floatsPerVertex
            let left = abs(v[o + s] - s0) < epsilon, top = abs(v[o + t] - t0) < epsilon
            let dx = left ? -(c.left + half) : c.right - half
            let dy = top ? -(c.top + half) : c.bottom - half
            v[o + s] = (left ? c.u0 : c.u1) - half
            v[o + t] = (top ? c.v0 : c.v1) - half
            v[o + posX] += dx * posPerS
            v[o + worldX] += dx * worldPerS
            v[o + posY] += dy * posPerT
            v[o + worldY] += dy * worldPerT
        }
    }
}
