// RenderHLE — mip chains built on the CPU for the high-quality setting (RHLEConfig.highQuality).
//
// Each level is a 2x2 box of the level above. Colour is weighted by alpha, so the transparent texels round a cut-out
// (whose colour is arbitrary, often black) do not darken its edge at a distance. When the image's alpha is a cut-out mask
// (almost every texel fully clear or fully opaque: foliage, fences, signs), each level's alpha is scaled so that the share of
// texels at or above the 0.5 alpha-test threshold stays that of level 0: averaged alpha alone falls below the threshold as the
// level shrinks and distant cut-outs thin out and vanish.
// Mirrored by Rush2049-Win/src/hle_mip.c (hle_mip_chain).

enum RHLEMipChain {
    struct Level {
        let w: Int, h: Int
        let rgba: [UInt8]
    }

    /// Level 0 (the image itself) down to 1x1.
    static func build(w: Int, h: Int, rgba: [UInt8]) -> [Level] {
        var levels = [Level(w: w, h: h, rgba: rgba)]
        guard w > 0, h > 0, rgba.count >= w * h * 4 else { return levels }
        let cutout = isCutoutMask(rgba)
        let coverage0 = cutout ? alphaTestCoverage(rgba, scale: 1) : 0
        var cur = levels[0]
        while cur.w > 1 || cur.h > 1 {
            var next = boxHalve(cur)
            if cutout { next = Level(w: next.w, h: next.h, rgba: preserveCoverage(next.rgba, target: coverage0)) }
            levels.append(next)
            cur = next
        }
        return levels
    }

    /// Alpha-weighted 2x2 box (an odd last row / column is folded into the box before it).
    static func boxHalve(_ src: Level) -> Level {
        let nw = max(1, src.w / 2), nh = max(1, src.h / 2)
        var out = [UInt8](repeating: 0, count: nw * nh * 4)
        src.rgba.withUnsafeBufferPointer { s in
            for y in 0..<nh {
                let y0 = min(2 * y, src.h - 1), y1 = min(2 * y + 1, src.h - 1)
                for x in 0..<nw {
                    let x0 = min(2 * x, src.w - 1), x1 = min(2 * x + 1, src.w - 1)
                    var r = 0, g = 0, b = 0, a = 0, rp = 0, gp = 0, bp = 0
                    for i in [(y0 * src.w + x0) * 4, (y0 * src.w + x1) * 4, (y1 * src.w + x0) * 4, (y1 * src.w + x1) * 4] {
                        let ta = Int(s[i + 3])
                        r += Int(s[i]); g += Int(s[i + 1]); b += Int(s[i + 2]); a += ta
                        rp += Int(s[i]) * ta; gp += Int(s[i + 1]) * ta; bp += Int(s[i + 2]) * ta
                    }
                    let o = (y * nw + x) * 4
                    if a > 0 {
                        out[o] = UInt8((rp + a / 2) / a); out[o + 1] = UInt8((gp + a / 2) / a); out[o + 2] = UInt8((bp + a / 2) / a)
                    } else {
                        out[o] = UInt8((r + 2) / 4); out[o + 1] = UInt8((g + 2) / 4); out[o + 2] = UInt8((b + 2) / 4)
                    }
                    out[o + 3] = UInt8((a + 2) / 4)
                }
            }
        }
        return Level(w: nw, h: nh, rgba: out)
    }

    /// A cut-out mask: some texels below the 0.5 threshold, and at most 5% of all texels partly transparent.
    static func isCutoutMask(_ rgba: [UInt8]) -> Bool {
        var below = 0, partial = 0
        let n = rgba.count / 4
        for i in 0..<n {
            let a = rgba[i * 4 + 3]
            if a < 128 { below += 1 }
            if a > 8 && a < 247 { partial += 1 }
        }
        return below > 0 && partial * 20 <= n
    }

    /// The share of texels whose alpha, times `scale`, passes the 0.5 alpha test.
    static func alphaTestCoverage(_ rgba: [UInt8], scale: Float) -> Float {
        let n = rgba.count / 4
        guard n > 0 else { return 0 }
        var pass = 0
        for i in 0..<n where Float(rgba[i * 4 + 3]) * scale >= 127.5 { pass += 1 }
        return Float(pass) / Float(n)
    }

    /// Raise the level's alpha so its alpha-test coverage comes closest to `target` (bisection on the scale). Never below the
    /// box average (scale >= 1): a mostly opaque texture's few clear texels average to 0.75 one level down, coverage rises above
    /// level 0's, and a scale below 1 then pushed some of them under the threshold (new holes: dark specks on the road).
    static func preserveCoverage(_ rgba: [UInt8], target: Float) -> [UInt8] {
        if alphaTestCoverage(rgba, scale: 1) >= target { return rgba }
        var lo: Float = 1, hi: Float = 8
        for _ in 0..<12 {
            let mid = (lo + hi) / 2
            if alphaTestCoverage(rgba, scale: mid) < target { lo = mid } else { hi = mid }
        }
        let scale = hi
        var out = rgba
        for i in stride(from: 3, to: out.count, by: 4) { out[i] = UInt8(min(255, (Float(out[i]) * scale).rounded())) }
        return out
    }
}
