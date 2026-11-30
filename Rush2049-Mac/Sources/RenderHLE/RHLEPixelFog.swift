// RenderHLE — per-pixel fog (high quality; NOT the N64's per-vertex fog).
//
// The RSP writes fog into each vertex's shade alpha, clamp(z/w * mul + ofs, 0, 255) with the fog mul / ofs of the
// G_MW_FOG word, and the RDP interpolates it across the triangle. On a large polygon whose vertices lie on both sides of
// the fog's start or end, the clamped vertex values interpolate to a visibly wrong ramp (bands along the polygon edges).
// With high quality the fragment shader evaluates the same formula per pixel from the fragment's own depth
// (RHLEShaders rhle_shade): the same fog where a vertex has it, no banding in between.
//
// The draw list carries the fog mul / ofs per object call (RHLEObjCall); a fogged draw outside a call takes the last
// call's. A draw uses them only if they reproduce every one of its vertices' fog alphas (within 1 of the RSP's value);
// otherwise it keeps the interpolated vertex fog.

import Foundation
import simd

struct RHLEPixelFog {
    /// Per draw: (mul, ofs) for the shader's per-pixel fog, nil = the vertex fog as is.
    private(set) var params: [SIMD2<Float>?]
    /// G_FOG in the draw's geometry mode (the RSP writes fog into the shade alpha).
    static let geometryFog: UInt32 = 0x10000

    init(frame f: RHLEFrame) {
        var out = [SIMD2<Float>?](repeating: nil, count: f.draws.count)
        var last: SIMD2<Float>? = nil
        let stride = RHLEFrame.vertexStride
        f.vertexData.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            for (i, d) in f.draws.enumerated() {
                if d.call >= 0 && d.call < f.calls.count { last = SIMD2(f.calls[d.call].fogMul, f.calls[d.call].fogOfs) }
                guard d.kind == 0, d.geomBits & RHLEPixelFog.geometryFog != 0, let fog = last, d.n > 0,
                      d.first + d.n <= f.vertexCount else { continue }
                var agrees = true
                for v in d.first..<(d.first + d.n) {
                    let p = raw.baseAddress!.advanced(by: v * stride)
                    let pos = p.assumingMemoryBound(to: Float.self)
                    let w = pos[3]
                    guard w > 0 else { continue }                  // behind the eye: the RSP uses |w|; never on screen
                    let zw = 2 * pos[2] / w - 1                       // pos.z = (z + w) / 2 (framebuffer clip)
                    let expected = min(max(zw * fog.x + fog.y, 0), 255)
                    let alpha = Float(p.load(fromByteOffset: 39, as: UInt8.self))
                    if abs(expected - alpha) > 1.5 { agrees = false; break }
                }
                if agrees { out[i] = fog }
            }
        }
        params = out
    }
}
