// RenderHLE — car paint reflections (high quality; NOT the N64's look).
//
// The N64 fakes the shine of a car with its SHEEN shell: the body's shape again, sphere-mapped with a fixed environment
// texture and alpha-blended over the paint. With high quality the renderer reflects the real surroundings instead:
//
//  - Environment: a 128 x 128 cube map around the player's car, one face re-rendered per display refresh (all six in about
//    6 refreshes), from the frame's own draw list: the 3D draws of the player's view, transformed from their world positions
//    (the draw list's vertex world: the game's camera-relative world space) by the face's view-projection, textured and
//    combined as in the main pass, without the player's car and wheels, the HUD's 3D icons or any 2D. A face is cleared to
//    transparent black and its draws set the stencil, where a last pass writes alpha 1: the mips (the blur of the paint's
//    reflection) are then coverage-weighted, and what the frame never drew (behind and above the game's camera) is not
//    reflected as a flat colour but as the average of what was drawn (RHLEShaders rhle_environment).
//  - Camera: from the projection of the player's car call (its x / y / w rows: the eye is where they vanish, the axes their
//    directions).
//  - Applied (RHLEShaders rhle_reflect) with a Fresnel term, capped, and faded where the normal is unreliable (silhouettes,
//    smoothed creases, the rim of the SHEEN shell's sphere map), to:
//      * a GLB car body (a pack's Dreamcast body, CAR<n>FRAME1 / HOOD): its interpolated world normal; the glTF materials
//        named as windows (WIND, WINS, BKWS, GLASS) a little more reflective and sharper than the paint;
//      * an N64 body: the SHEEN shell itself. Its texgen st is the normal in the camera's lookat axes; the shell's colour
//        becomes the reflected environment, its alpha (the game's sheen strength) is kept and raised at grazing angles.
//    Both stay well short of chrome: at normal incidence 4% (paint) / 8% (glass) of the environment.
//
// Off (high quality off, or RHLEConfig.reflections false): nothing of this runs and texture 8 is a black cube no draw samples.

import Foundation
import Metal
import simd

public final class RHLEEnvironmentMap {
    public static let faceSize = 128
    static let near: Float = 2, far: Float = 60000
    /// Depth and the coverage stencil (every draw sets it; the coverage pass then writes alpha 1 there).
    static let depthFormat = MTLPixelFormat.depth32Float_stencil8
    /// Player car and wheel calls closer than this to the capture centre are left out of the cube (they would fill it).
    static let ownCarRadius: Float = 200

    public let cube: MTLTexture
    let depth: MTLTexture
    let black: MTLTexture
    private(set) var nextFace = 0
    /// Faces rendered so far (the map is used once all six exist).
    private(set) var facesRendered = 0
    var ready: Bool { facesRendered >= 6 }
    private var ring: [MTLBuffer] = []
    private var ringIndex = 0

    init?(device: MTLDevice) {
        let n = RHLEEnvironmentMap.faceSize
        let cd = MTLTextureDescriptor.textureCubeDescriptor(pixelFormat: .rgba8Unorm, size: n, mipmapped: true)
        cd.usage = [.renderTarget, .shaderRead]
        cd.storageMode = .private
        let dd = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: RHLEEnvironmentMap.depthFormat, width: n, height: n, mipmapped: false)
        dd.usage = .renderTarget
        dd.storageMode = .private
        let bd = MTLTextureDescriptor.textureCubeDescriptor(pixelFormat: .rgba8Unorm, size: 1, mipmapped: false)
        guard let c = device.makeTexture(descriptor: cd), let d = device.makeTexture(descriptor: dd),
              let b = device.makeTexture(descriptor: bd) else { return nil }
        var zero: UInt32 = 0xFF00_0000
        for face in 0..<6 { b.replace(region: MTLRegionMake2D(0, 0, 1, 1), mipmapLevel: 0, slice: face, withBytes: &zero, bytesPerRow: 4, bytesPerImage: 4) }
        cube = c; depth = d; black = b
    }

    func vertexBuffer(_ data: Data, device: MTLDevice) -> MTLBuffer? {
        let n = max(16, data.count)
        if ring.count < 3 { ring.append(device.makeBuffer(length: n, options: .storageModeShared)!) }
        ringIndex = (ringIndex + 1) % ring.count
        if ring[ringIndex].length < n { ring[ringIndex] = device.makeBuffer(length: n * 3 / 2, options: .storageModeShared)! }
        let b = ring[ringIndex]
        data.withUnsafeBytes { b.contents().copyMemory(from: $0.baseAddress!, byteCount: data.count) }
        return b
    }

    func advance() { nextFace = (nextFace + 1) % 6; facesRendered += 1 }

    /// Clip from (world - centre) for cube face `face` (Metal / D3D / GL face order +X -X +Y -Y +Z -Z and their (s, t)
    /// conventions: texel row 0 is the top, NDC y = +1).
    static func faceViewProjection(_ face: Int, centre: SIMD3<Float>) -> simd_float4x4 {
        // rows of the clip x, y and w over the direction d
        let (rx, ry, rw): (SIMD3<Float>, SIMD3<Float>, SIMD3<Float>)
        switch face {
        case 0: (rx, ry, rw) = (SIMD3(0, 0, -1), SIMD3(0, 1, 0), SIMD3(1, 0, 0))
        case 1: (rx, ry, rw) = (SIMD3(0, 0, 1), SIMD3(0, 1, 0), SIMD3(-1, 0, 0))
        case 2: (rx, ry, rw) = (SIMD3(1, 0, 0), SIMD3(0, 0, -1), SIMD3(0, 1, 0))
        case 3: (rx, ry, rw) = (SIMD3(1, 0, 0), SIMD3(0, 0, 1), SIMD3(0, -1, 0))
        case 4: (rx, ry, rw) = (SIMD3(1, 0, 0), SIMD3(0, 1, 0), SIMD3(0, 0, 1))
        default: (rx, ry, rw) = (SIMD3(-1, 0, 0), SIMD3(0, 1, 0), SIMD3(0, 0, -1))
        }
        let a = far / (far - near), b = -far * near / (far - near)
        let rz = rw * a
        func row(_ r: SIMD3<Float>, _ k: Float) -> SIMD4<Float> { SIMD4(r, k - simd_dot(r, centre)) }
        let R = [row(rx, 0), row(ry, 0), row(rz, b), row(rw, 0)]
        // simd matrices are column-major: column j holds element j of every row
        return simd_float4x4(columns: (SIMD4(R[0].x, R[1].x, R[2].x, R[3].x), SIMD4(R[0].y, R[1].y, R[2].y, R[3].y),
                                       SIMD4(R[0].z, R[1].z, R[2].z, R[3].z), SIMD4(R[0].w, R[1].w, R[2].w, R[3].w)))
    }
}

/// The camera of a 3D call, from its projection (world -> clip, column vectors): the eye, where clip x, y and w all vanish,
/// and the axes along which they grow.
struct RHLECamera {
    var eye: SIMD3<Float>, right: SIMD3<Float>, up: SIMD3<Float>, forward: SIMD3<Float>

    init?(projection P: simd_float4x4) {
        func row(_ r: Int) -> SIMD4<Float> { SIMD4(P.columns.0[r], P.columns.1[r], P.columns.2[r], P.columns.3[r]) }
        let x = row(0), y = row(1), w = row(3)
        let A = simd_float3x3(rows: [SIMD3(x.x, x.y, x.z), SIMD3(y.x, y.y, y.z), SIMD3(w.x, w.y, w.z)])
        guard abs(A.determinant) > 1e-12 else { return nil }
        eye = A.inverse * SIMD3(-x.w, -y.w, -w.w)
        forward = simd_normalize(SIMD3(w.x, w.y, w.z))
        var r = SIMD3(x.x, x.y, x.z); r -= simd_dot(r, forward) * forward
        var u = SIMD3(y.x, y.y, y.z); u -= simd_dot(u, forward) * forward
        guard simd_length(r) > 1e-9, simd_length(u) > 1e-9 else { return nil }
        right = simd_normalize(r); u -= simd_dot(u, right) * right; up = simd_normalize(u)
    }
}

/// What a frame's environment pass draws and from where (cached per frame).
struct RHLEEnvironmentScene {
    var camera: RHLECamera
    var centre: SIMD3<Float>
    /// The 3D draws of the player's view, in order, without the player's car / wheels and the HUD's 3D icons.
    var draws: [Int]
    /// Object calls of car bodies (CAR<n>FRAME1 / HOOD) and N64 SHEEN shells.
    var bodyCalls: Set<Int>, sheenCalls: Set<Int>

    init?(frame f: RHLEFrame) {
        // the player's car: the CAR<n>FRAME1 call nearest its camera, in the first view
        guard let firstView = f.draws.first(where: { $0.kind == 0 && $0.n > 0 })?.scissor else { return nil }
        var best: (call: Int, dist: Float, cam: RHLECamera)? = nil
        var bodies = Set<Int>(), sheens = Set<Int>()
        for (ci, c) in f.calls.enumerated() where c.objectIndex >= 0 && c.objectIndex < f.objects.count {
            let name = f.objects[c.objectIndex].name
            guard name.hasPrefix("CAR") else { continue }
            if name.hasSuffix("SHEEN") { sheens.insert(ci); continue }
            guard name.contains("FRAME") || name.hasSuffix("HOOD") else { continue }
            bodies.insert(ci)
            guard c.drawCount > 0, c.firstDraw < f.draws.count, f.draws[c.firstDraw].scissor == firstView,
                  let cam = RHLECamera(projection: c.proj) else { continue }
            let pos = SIMD3(c.mv.columns.3.x, c.mv.columns.3.y, c.mv.columns.3.z)
            let d = simd_distance(pos, cam.eye)
            if best == nil || d < best!.dist { best = (ci, d, cam) }
        }
        guard let player = best else { return nil }
        let pc = f.calls[player.call]
        centre = SIMD3(pc.mv.columns.3.x, pc.mv.columns.3.y, pc.mv.columns.3.z)
        camera = player.cam
        bodyCalls = bodies; sheenCalls = sheens
        var own = Set<Int>()
        for (ci, c) in f.calls.enumerated() where c.objectIndex >= 0 && c.objectIndex < f.objects.count {
            let name = f.objects[c.objectIndex].name
            guard name.hasPrefix("CAR") || name.hasPrefix("WHEEL") else { continue }
            let pos = SIMD3(c.mv.columns.3.x, c.mv.columns.3.y, c.mv.columns.3.z)
            if simd_distance(pos, centre) < RHLEEnvironmentMap.ownCarRadius { own.insert(ci) }
        }
        var list: [Int] = []
        f.vertexData.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            for (i, d) in f.draws.enumerated() where d.kind == 0 && d.n > 0 && d.scissor == firstView && d.first + d.n <= f.vertexCount {
                if d.call >= 0 && own.contains(d.call) { continue }
                var wMax = -Float.infinity
                for v in stride(from: d.first, to: d.first + d.n, by: 1) {
                    wMax = max(wMax, raw.baseAddress!.advanced(by: v * RHLEFrame.vertexStride + 12).assumingMemoryBound(to: Float.self).pointee)
                }
                if wMax < RHLEWidescreenLayout.iconMaxW { continue }   // the HUD's 3D icons
                list.append(i)
            }
        }
        draws = list
    }

    /// Glass of a glTF car body, by its material's name.
    static func isGlass(material: String) -> Bool {
        let m = material.uppercased()
        return ["WIND", "WINS", "BKWS", "GLASS"].contains { m.contains($0) }
    }
}
