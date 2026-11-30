// tools/remaster/test/repaint/main.swift: repaintable car models in RHLEModelLibrary (Rush2049-Mac/Sources/RenderHLE/RHLEModels.swift).
// A <OBJ>@paint.glb is used when no per-paint file matches, its texture is fixed + w1 C1 + w2 C2 + w3 C3 for the call's
// colours, one model is kept per colour triple, and an empty SHEEN@paint.glb draws nothing.
// Built and run by tools/remaster/test_repaint.sh on the fixture of make_fixture.py.
import Foundation
import Metal

var failures = 0
func check(_ ok: Bool, _ what: String) {
    print((ok ? "PASS " : "FAIL ") + what)
    if !ok { failures += 1 }
}

func rgba5551(_ r: Int, _ g: Int, _ b: Int) -> UInt16 { UInt16(r << 11 | g << 6 | b << 1 | 1) }

func texels(_ t: MTLTexture) -> [UInt8] {
    var px = [UInt8](repeating: 0, count: t.width * t.height * 4)
    px.withUnsafeMutableBytes { t.getBytes($0.baseAddress!, bytesPerRow: t.width * 4, from: MTLRegionMake2D(0, 0, t.width, t.height), mipmapLevel: 0) }
    return px
}

guard let device = MTLCreateSystemDefaultDevice() else { print("SKIP no Metal device"); exit(0) }
let fixture = URL(fileURLWithPath: CommandLine.arguments[1])
let library = RHLEModelLibrary(device: device, resources: nil)
library.setPack(fixture)

let red = rgba5551(31, 0, 0), grey = rgba5551(20, 20, 20), blue = rgba5551(0, 0, 31)
let perPaint = library.model(name: "CAR3FRAME1", lod: 0, paint: 5, trim: (1, 1), colors: (red, grey, blue))
check(perPaint?.primitives.first?.texture.map { texels($0)[0] } == 0, "a per-paint file wins over the repaintable one")

guard let m = library.model(name: "CAR3FRAME1", lod: 0, paint: 7, trim: (2, 2), colors: (red, grey, blue)),
      let tex = m.primitives.first?.texture else { print("FAIL no repaintable model"); exit(1) }
let px = texels(tex)
check(Array(px[0..<4]) == [255, 0, 0, 255], "primary weight 1 gives the primary colour: \(Array(px[0..<4]))")
let half = UInt8((Float(20) / 31 * 255 * Float(128) / 255 + 0.5).rounded(.down))
check(Array(px[4..<8]) == [half, half, half, 255], "second weight 0.5 gives half the second colour: \(Array(px[4..<8]))")
check(Array(px[8..<12]) == [0, 0, 255, 255], "third weight 1 gives the third colour: \(Array(px[8..<12]))")
check(Array(px[12..<16]) == [10, 20, 30, 255], "unpainted texels keep the fixed colour: \(Array(px[12..<16]))")

let again = library.model(name: "CAR3FRAME1", lod: 0, paint: 7, trim: (2, 2), colors: (red, grey, blue))
check(again === m, "one model per colour triple")
let other = library.model(name: "CAR3FRAME1", lod: 0, paint: nil, trim: nil, colors: (blue, grey, red))
check(other !== m && other?.primitives.first?.texture.map { Array(texels($0)[0..<4]) } == [0, 0, 255, 255], "another triple is built with its own colours")
check(library.model(name: "CAR3FRAME1", lod: 0, paint: 7) == nil, "without colours there is no repaint")
check(library.model(name: "CAR3SHEEN", lod: 0, colors: (red, grey, blue))?.primitives.isEmpty == true, "the SHEEN shell is empty")
// in the app the models build on a background queue: nil until ready, then the model
let background = RHLEModelLibrary(device: device, resources: nil)
background.buildsInBackground = true
background.setPack(fixture)
let first = background.model(name: "CAR3FRAME1", lod: 0, colors: (red, grey, blue))
var later: RHLEModel?
for _ in 0..<200 where later == nil {
    Thread.sleep(forTimeInterval: 0.01)
    later = background.model(name: "CAR3FRAME1", lod: 0, colors: (red, grey, blue))
}
check(first == nil && later?.primitives.first?.texture.map { Array(texels($0)[0..<4]) } == [255, 0, 0, 255],
      "a background build returns nil at first, then the repainted model")
exit(failures == 0 ? 0 : 1)
