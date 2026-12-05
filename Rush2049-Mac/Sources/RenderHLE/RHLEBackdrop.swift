// RenderHLE — the front end's 4:3 background extended across a wider target (high quality; NOT the N64's picture).
//
// The game draws its front-end screens for a 4:3 picture, which the renderer centres on a wider target (RHLEConfig.aspect).
// With high quality and the host's go-ahead (RHLEConfig.backdrop: the front end, not a race), the sides are filled from the
// screen's own background art:
//
//  - the background: the run of texture rectangles that tiles the framebuffer (RHLEWidescreenBackdrop.draws), drawn alone into
//    a 4:3 picture of the target's height (updateBackdrop, before the frame's pass; mipmapped);
//  - each side shows the picture's edge columns stretched across it, heavily blurred (a coarse mip level, then a 9 x 9 Gaussian
//    of taps over it) and darkened toward the target's edge: the title's skyline and the menus' circuit board alike.
//
// The 4:3 picture itself, the menu's elements and the 3D are drawn as before, over the sides. Off (high quality off, a 4:3
// target, the race layout, the host's backdrop off, no full-screen background): nothing is drawn and the frame is the same.
//
// NEW: when the pack's local/ folder has a wide picture of the background, <pack>/local/wide/<KEY>.png (KEY: the texture key of
// one of the background's own textures, the first that has one; tools/remaster/ui_blender/ui_bg.py), the sides show that picture
// instead, sharp and whole: its height the target's, its middle on the 4:3 picture's middle (its centre 4:3 is the art the
// background's own textures carry, so they meet without a seam); the 4:3 picture is then not encoded. hle_backdrop.c likewise.
//
// NEW: with a <KEY>.cover file beside it ("picture X Y W H rows R look L": the game's picture's rectangle in the wide picture, in
// its pixels; the share of that picture's height kept on the target, from its top; L 1: the page's look), the wide picture covers
// the whole target instead, at its own aspect, as the page's loading screen does (web/shell/site.css .loader-art; with look 1 its
// vignette, bottom fade, brightness and saturation, in the target's terms): the picture as wide as the target unless that shows
// less than R of its height, then as high as R of it; never less than the target's height; its top on the target's top, its
// middle on the target's middle (the wide picture's sides past the picture fill a wider target). The background's own draws are
// not drawn (encode), the rest of the frame is. A 4:3 target too. tools/remaster/title_wide.py writes the title screen's.
//
// NEW: with "layers 1" at the end of the .cover (the menus' background, tools/remaster/menubg.py) the wide picture has holes (its
// circuit traces) and covers only a target wider than 4:3 (a 4:3 target draws the game's own strips, whose holes show the game's
// own glow); behind its holes it shows the background's under-layers (RHLEWidescreenBackdrop.background: the four quads of the
// moving glow and the clears), drawn alone into the 4:3 picture and mirrored about the picture's left and right edges outside it
// (the glow's quads are mirror images of each other, so the mirror continues them): the glow moves on the whole target as in the
// 4:3 frame. hle_backdrop.c likewise.

import Foundation
import Metal
import simd

/// The uniforms of rhle_backdrop_fs (buffer 0).
struct RHLEBackdropU {
    var picture = SIMD4<Float>()   // the 4:3 picture's left edge and width on the target, the target's height and width (px)
    var blur = SIMD4<Float>()      // the blur's mip level, the edge band stretched across a side (picture widths)
    var shade = SIMD4<Float>()     // the sides' brightness at the picture's edge, at the target's edge
    var wide = SIMD4<Float>()      // a wide picture: x its width / height, y 1 when it is drawn (2: covering), z 1: the page's look
    var cover = SIMD4<Float>()     // covering: the picture's left edge on the target (px), its scale, the wide picture's size
    var coverPic = SIMD4<Float>()  // the picture's rectangle in the wide picture (x, y, width, height; its pixels)
    var layers = SIMD4<Float>()    // x 1: the wide picture's holes show the 4:3 picture of the under-layers (mirrored outside it)
}

final class RHLEBackdrop {
    /// the band of the picture's edge stretched across a side, in picture widths.
    static let blurBand: Float = 0.10
    /// the blur's mip level is the one about this many texels across the picture.
    static let blurTexelsAcross: Float = 64
    /// the sides' brightness next to the picture and at the target's edge.
    static let shadeNear: Float = 0.50, shadeFar: Float = 0.28

    /// The 4:3 background picture (mipmapped), its multisampled colour and depth targets.
    private(set) var art: MTLTexture?
    private var drawTarget: MTLTexture?
    private var depth: MTLTexture?
    private var samples = 0
    private var pipelineState: MTLRenderPipelineState?
    private var pipelineSamples = 0
    /// The background draws of the last frame looked at.
    private var drawsCache: (frame: RHLEFrame, background: (keep: [Bool], under: [Bool])?)?
    /// The frame and target size `art` was drawn for (nil: nothing to draw).
    var ready: (frame: RHLEFrame, width: Int, height: Int)?
    /// True while the background is encoded into `art` (the renderer's encode draws no sides then).
    var encoding = false
    /// The wide picture of the background (<pack>/local/wide/<KEY>.png), the key it was looked up for, its width / height.
    private(set) var wide: MTLTexture?
    private(set) var wideAspect: Float = 0
    private var wideKey: UInt64?
    /// This frame's sides show the wide picture.
    var useWide = false
    /// <KEY>.cover: the wide picture covers the target (the picture's rectangle in it, the share of its height kept, the page's look).
    private(set) var cover: (picture: SIMD4<Float>, rows: Float, look: Bool, layers: Bool)?
    /// The background draws a covering picture stands for (encode leaves them out).
    var coverKeep: [Bool]?
    private var mipQueue: MTLCommandQueue?

    /// The covering picture's place on a width x height target: the picture's left edge (px) and its scale (target px per wide
    /// picture px); its top is the target's top.
    func coverPlace(width: Int, height: Int) -> (x0: Float, scale: Float)? {
        guard let c = cover else { return nil }
        let pw = c.picture.z, ph = c.picture.w, W = Float(width), H = Float(height)
        let s = max(min(W / pw, H / (c.rows * ph)), H / ph)
        return ((W - s * pw) / 2, s)
    }

    /// The wide picture for a background whose draws are `keep`: the first of their textures' keys with a file in `folder`
    /// (the pack's local/wide), loaded once per background.
    func wideLookup(frame: RHLEFrame, keep: [Bool], folder: URL?, device: MTLDevice) {
        var keys: [UInt64] = []
        for (i, d) in frame.draws.enumerated() where i < keep.count && keep[i] {
            if let t = d.tex.first, t >= 0, t < frame.textures.count { keys.append(frame.textures[t].key) }
        }
        guard keys.first != wideKey else { return }
        wideKey = keys.first
        wide = nil
        cover = nil
        guard let folder else { return }
        for k in keys {
            let url = folder.appendingPathComponent(String(format: "%016llX.png", k))
            guard let png = RHLEImage.loadPNG(url) else { continue }
            let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: png.w, height: png.h, mipmapped: true)
            d.usage = .shaderRead
            guard let t = device.makeTexture(descriptor: d) else { return }
            png.rgba.withUnsafeBytes { t.replace(region: MTLRegionMake2D(0, 0, png.w, png.h), mipmapLevel: 0,
                                                  withBytes: $0.baseAddress!, bytesPerRow: png.w * 4) }
            if mipQueue == nil { mipQueue = device.makeCommandQueue() }
            if let cb = mipQueue?.makeCommandBuffer(), let blit = cb.makeBlitCommandEncoder() {   // its smaller levels (a covering picture is drawn smaller)
                blit.generateMipmaps(for: t)
                blit.endEncoding()
                cb.commit()
                cb.waitUntilCompleted()
            }
            wide = t
            wideAspect = Float(png.w) / Float(png.h)
            let coverURL = folder.appendingPathComponent(String(format: "%016llX.cover", k))
            if let text = try? String(contentsOf: coverURL, encoding: .utf8) {
                let w = text.split(whereSeparator: { $0 == " " || $0 == "\n" }).map(String.init)
                func num(after key: String, _ n: Int) -> [Float]? {
                    guard let i = w.firstIndex(of: key), i + n < w.count else { return nil }
                    let v = w[(i + 1)...(i + n)].compactMap { Float($0) }
                    return v.count == n ? v : nil
                }
                if let p = num(after: "picture", 4), let r = num(after: "rows", 1), p[2] > 0, p[3] > 0, r[0] > 0 {
                    cover = (SIMD4(p[0], p[1], p[2], p[3]), r[0], (num(after: "look", 1)?[0] ?? 0) > 0.5,
                             (num(after: "layers", 1)?[0] ?? 0) > 0.5)
                }
            }
            let how = cover == nil ? "" : cover!.layers ? ", covering, the under-layers in its holes" : ", covering"
            FileHandle.standardError.write(Data("[hle] front-end backdrop: wide picture \(url.path) (\(png.w)x\(png.h))\(how)\n".utf8))
            return
        }
    }

    func draws(of frame: RHLEFrame) -> [Bool]? { background(of: frame)?.keep }

    func background(of frame: RHLEFrame) -> (keep: [Bool], under: [Bool])? {
        if let c = drawsCache, c.frame === frame { return c.background }
        let b = RHLEWidescreenBackdrop.background(of: frame)
        drawsCache = (frame, b)
        return b
    }

    /// The picture and its draw targets for a width x height picture drawn with `samples` samples per pixel.
    func targets(device: MTLDevice, colorFormat: MTLPixelFormat, depthFormat: MTLPixelFormat, width: Int, height: Int,
                 samples: Int) -> (draw: MTLTexture, resolve: MTLTexture?, depth: MTLTexture)? {
        if art?.width != width || art?.height != height || self.samples != samples {
            let ad = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: colorFormat, width: width, height: height, mipmapped: true)
            ad.usage = [.renderTarget, .shaderRead]
            ad.storageMode = .private
            art = device.makeTexture(descriptor: ad)
            drawTarget = nil
            if samples > 1 {
                let md = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: colorFormat, width: width, height: height, mipmapped: false)
                md.textureType = .type2DMultisample; md.sampleCount = samples
                md.usage = .renderTarget; md.storageMode = .private
                drawTarget = device.makeTexture(descriptor: md)
            }
            let dd = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: depthFormat, width: width, height: height, mipmapped: false)
            dd.usage = .renderTarget; dd.storageMode = .private
            if samples > 1 { dd.textureType = .type2DMultisample; dd.sampleCount = samples }
            depth = device.makeTexture(descriptor: dd)
            self.samples = samples
        }
        guard let a = art, let d = depth else { return nil }
        if samples > 1 { guard let m = drawTarget else { return nil }; return (m, a, d) }
        return (a, nil, d)
    }

    func pipeline(device: MTLDevice, library: MTLLibrary, colorFormat: MTLPixelFormat, depthFormat: MTLPixelFormat,
                  samples: Int) -> MTLRenderPipelineState? {
        if let p = pipelineState, pipelineSamples == samples { return p }
        let d = MTLRenderPipelineDescriptor()
        d.vertexFunction = library.makeFunction(name: "rhle_backdrop_vs")
        d.fragmentFunction = library.makeFunction(name: "rhle_backdrop_fs")
        d.colorAttachments[0].pixelFormat = colorFormat
        d.depthAttachmentPixelFormat = depthFormat
        d.rasterSampleCount = samples
        pipelineState = try? device.makeRenderPipelineState(descriptor: d)
        pipelineSamples = samples
        return pipelineState
    }

    static let shaderSource = """

    // ---- the front end's background on a wider target (RHLEBackdrop.swift) ----
    struct RHLEBackdropU { float4 picture; float4 blur; float4 shade; float4 wide; float4 cover; float4 coverPic; float4 layers; };
    struct RHLEBackdropOut { float4 pos [[position]]; };
    vertex RHLEBackdropOut rhle_backdrop_vs(uint vid [[vertex_id]]) {
        float2 p = float2(float((vid << 1) & 2), float(vid & 2));
        RHLEBackdropOut o; o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0); return o;
    }
    fragment float4 rhle_backdrop_fs(RHLEBackdropOut in [[stage_in]], constant RHLEBackdropU& u [[buffer(0)]],
                                     texture2d<float> art [[texture(0)]], sampler s [[sampler(0)]],
                                     texture2d<float> wideArt [[texture(1)]]) {
        if (u.wide.y > 1.5) {   // covering: the wide picture over the whole target
            float2 q = float2(u.coverPic.x + (in.pos.x - u.cover.x) / u.cover.y, u.coverPic.y + in.pos.y / u.cover.y);
            float4 wa = wideArt.sample(s, q / u.cover.zw);
            float3 c = wa.rgb;
            if (u.layers.x > 0.5) {   // the under-layers behind the holes: the 4:3 picture, mirrored about its left and right edges
                float2 pq = (q - u.coverPic.xy) / u.coverPic.zw;
                float m = fmod(pq.x, 2.0);
                if (m < 0.0) m += 2.0;
                pq.x = m > 1.0 ? 2.0 - m : m;
                float3 under = art.sample(s, float2(pq.x, clamp(pq.y, 0.0, 1.0)), level(0.0)).rgb;
                c = mix(under, wa.rgb, wa.a);
            }
            if (u.wide.z > 0.5) {   // the page's look (site.css .loader-art), in the target's terms
                float ty = in.pos.y / u.picture.z;
                float2 e = float2((in.pos.x - 0.5 * u.picture.w) / (0.70711 * u.picture.w), (ty - 0.35) / 0.91924);
                c *= 1.0 - 0.55 * clamp((length(e) - 0.55) / 0.45, 0.0, 1.0);
                float a = ty < 0.72 ? 0.78 * clamp((ty - 0.45) / 0.27, 0.0, 1.0) : mix(0.78, 1.0, clamp((ty - 0.72) / 0.20, 0.0, 1.0));
                c = mix(c, float3(5.0, 7.0, 12.0) / 255.0, a) * 0.94;
                c = clamp(float3x3(float3(0.213 + 0.787 * 1.05, 0.213 - 0.213 * 1.05, 0.213 - 0.213 * 1.05),
                                   float3(0.715 - 0.715 * 1.05, 0.715 + 0.285 * 1.05, 0.715 - 0.715 * 1.05),
                                   float3(0.072 - 0.072 * 1.05, 0.072 - 0.072 * 1.05, 0.072 + 0.928 * 1.05)) * c, 0.0, 1.0);
            }
            return float4(c, 1.0);
        }
        if (u.wide.y > 0.5) {   // the wide picture: the target's height, centred on the target
            float wu = 0.5 + (in.pos.x - u.picture.w * 0.5) / (u.picture.z * u.wide.x);
            return float4(wideArt.sample(s, float2(wu, in.pos.y / u.picture.z)).rgb, 1.0);
        }
        float p = (in.pos.x - u.picture.x) / u.picture.y;   // picture widths from the picture's left edge
        float v = in.pos.y / u.picture.z;
        // the edge band stretched across the side (mirrored at the picture's edge), blurred, darkened outward
        bool left = p < 0.0;
        float band = u.blur.y;
        float sideWidth = left ? u.picture.x / u.picture.y : (u.picture.w - u.picture.x - u.picture.y) / u.picture.y;
        float t = clamp((left ? -p : p - 1.0) / max(sideWidth, 1e-4), 0.0, 1.0);
        float x = left ? t * band : 1.0 - t * band;
        float lv = u.blur.x;
        float2 texel = 1.0 / float2(max(art.get_width(uint(lv)), 1u), max(art.get_height(uint(lv)), 1u));
        float3 sum = 0.0; float total = 0.0;
        for (int j = -4; j <= 4; j++) {
            for (int i = -4; i <= 4; i++) {
                float k = exp(-float(i * i + j * j) / 8.0);
                sum += k * art.sample(s, float2(x, v) + float2(i, j) * texel, level(lv)).rgb;
                total += k;
            }
        }
        return float4(sum / total * mix(u.shade.x, u.shade.y, t), 1.0);
    }
    """
}

extension RHLERenderer {
    /// The 4:3 picture's place on a width-wide target of `height` (left edge, width; px).
    static func pictureSpan(width: Int, height: Int) -> (x0: Float, width: Float) {
        let pw = min(Float(width), Float(height) * 4 / 3)
        return ((Float(width) - pw) / 2, pw)
    }

    /// High quality, a front-end screen on a target wider than 4:3 (config.backdrop): its background drawn alone into the 4:3
    /// picture the next encode of `frame` at width x height extends across the sides. Call before that encode's pass, on its
    /// command buffer; it does nothing otherwise (and the encode draws no sides).
    public func updateBackdrop(_ frame: RHLEFrame, commandBuffer cb: MTLCommandBuffer, width: Int, height: Int, vertices: Data? = nil) {
        backdrop.ready = nil
        backdrop.coverKeep = nil
        guard config.highQuality, config.backdrop, !config.raceLayout, pass == .normal, width > 0, height > 0,
              let background = backdrop.background(of: frame) else { return }
        let keep = background.keep
        let wider = Float(width) > Float(height) * 4 / 3 + 1
        // looked up by the picture's own draws, not the layers under it (the menus' glow quads are the same on every screen
        // that has them: the track-select picture would find the main menu's wide picture)
        let own = zip(keep, background.under).map { $0 && !$1 }
        backdrop.wideLookup(frame: frame, keep: own, folder: textures.localFolder?.textures.deletingLastPathComponent()
                                .appendingPathComponent("wide"), device: device)
        backdrop.useWide = backdrop.wide != nil
        let layered = backdrop.useWide && backdrop.cover?.layers == true
        if backdrop.useWide && backdrop.cover != nil && !layered {   // covering: the background's own draws are left out of the encode
            backdrop.coverKeep = keep
            backdrop.ready = (frame, width, height)
            return
        }
        guard wider else { return }   // a 4:3 target: only a covering picture without layers
        if backdrop.useWide && !layered { backdrop.ready = (frame, width, height); return }   // the wide picture: no 4:3 picture to encode
        let drawn = layered ? background.under : keep   // layered: the under-layers alone, the wide picture is drawn over them
        let pw = Int(RHLERenderer.pictureSpan(width: width, height: height).width.rounded())
        guard let t = backdrop.targets(device: device, colorFormat: colorFormat, depthFormat: depthFormat, width: pw, height: height,
                                       samples: sampleCount) else { return }
        let rp = MTLRenderPassDescriptor()
        rp.colorAttachments[0].texture = t.draw
        rp.colorAttachments[0].loadAction = .clear
        rp.colorAttachments[0].clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)   // the app's clear
        if let resolve = t.resolve {
            rp.colorAttachments[0].resolveTexture = resolve
            rp.colorAttachments[0].storeAction = .multisampleResolve
        } else {
            rp.colorAttachments[0].storeAction = .store
        }
        rp.depthAttachment.texture = t.depth
        rp.depthAttachment.loadAction = .clear
        rp.depthAttachment.clearDepth = 1.0
        rp.depthAttachment.storeAction = .dontCare
        guard let enc = cb.makeRenderCommandEncoder(descriptor: rp) else { return }
        let aspect = config.aspect, filter = drawFilter
        config.aspect = 4.0 / 3.0
        drawFilter = { drawn[$0] }
        backdrop.encoding = true
        encode(frame, into: enc, width: pw, height: height, vertices: vertices)
        backdrop.encoding = false
        config.aspect = aspect
        drawFilter = filter
        enc.endEncoding()
        guard let art = backdrop.art, let blit = cb.makeBlitCommandEncoder() else { return }
        blit.generateMipmaps(for: art)
        blit.endEncoding()
        if layered { backdrop.coverKeep = keep }   // the wide picture covers: the background's own draws are left out of the encode
        backdrop.ready = (frame, width, height)
    }

    /// The sides of the target beyond the 4:3 picture, from the background updateBackdrop drew for this frame and size (encode,
    /// before the frame's draws).
    func encodeBackdropSides(_ frame: RHLEFrame, into enc: MTLRenderCommandEncoder, width: Int, height: Int) {
        guard !backdrop.encoding, pass == .normal, config.backdrop, let r = backdrop.ready, r.frame === frame,
              r.width == width, r.height == height,
              let art = backdrop.useWide && backdrop.cover?.layers != true ? backdrop.wide : backdrop.art,
              let ps = backdrop.pipeline(device: device, library: library, colorFormat: colorFormat, depthFormat: depthFormat,
                                         samples: sampleCount),
              let samp = sampler(modeS: 2, modeT: 2, linear: true, mip: true) else { return }
        let span = RHLERenderer.pictureSpan(width: width, height: height)
        var u = RHLEBackdropU()
        u.picture = SIMD4(span.x0, span.width, Float(height), Float(width))
        let blurLevel = min(max(log2(span.width / RHLEBackdrop.blurTexelsAcross), 0), Float(art.mipmapLevelCount - 1))
        u.blur = SIMD4(blurLevel, RHLEBackdrop.blurBand, 0, 0)
        u.shade = SIMD4(RHLEBackdrop.shadeNear, RHLEBackdrop.shadeFar, 0, 0)
        let place = backdrop.useWide ? backdrop.coverPlace(width: width, height: height) : nil
        u.wide = SIMD4(backdrop.wideAspect, place != nil ? 2 : backdrop.useWide ? 1 : 0, place != nil && backdrop.cover?.look == true ? 1 : 0, 0)
        if let place, let c = backdrop.cover, let w = backdrop.wide {
            u.cover = SIMD4(place.x0, place.scale, Float(w.width), Float(w.height))
            u.coverPic = c.picture
            u.layers = SIMD4(c.layers ? 1 : 0, 0, 0, 0)
        }
        enc.setRenderPipelineState(ps)
        enc.setDepthStencilState(depthState(compare: false, update: false))
        enc.setDepthBias(0, slopeScale: 0, clamp: 0)
        enc.setFragmentBytes(&u, length: MemoryLayout<RHLEBackdropU>.stride, index: 0)
        enc.setFragmentTexture(art, index: 0)
        enc.setFragmentTexture(backdrop.useWide ? backdrop.wide : art, index: 1)
        enc.setFragmentSamplerState(samp, index: 0)
        let left = Int(span.x0.rounded(.up)), right = Int((span.x0 + span.width).rounded(.down))
        for (x0, x1) in place != nil ? [(0, width)] : [(0, left), (right, width)] where x1 > x0 {
            enc.setScissorRect(MTLScissorRect(x: x0, y: 0, width: x1 - x0, height: height))
            enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        }
    }
}
