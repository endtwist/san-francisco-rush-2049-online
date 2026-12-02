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

import Foundation
import Metal
import simd

/// The uniforms of rhle_backdrop_fs (buffer 0).
struct RHLEBackdropU {
    var picture = SIMD4<Float>()   // the 4:3 picture's left edge and width on the target, the target's height and width (px)
    var blur = SIMD4<Float>()      // the blur's mip level, the edge band stretched across a side (picture widths)
    var shade = SIMD4<Float>()     // the sides' brightness at the picture's edge, at the target's edge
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
    private var drawsCache: (frame: RHLEFrame, keep: [Bool]?)?
    /// The frame and target size `art` was drawn for (nil: nothing to draw).
    var ready: (frame: RHLEFrame, width: Int, height: Int)?
    /// True while the background is encoded into `art` (the renderer's encode draws no sides then).
    var encoding = false

    func draws(of frame: RHLEFrame) -> [Bool]? {
        if let c = drawsCache, c.frame === frame { return c.keep }
        let keep = RHLEWidescreenBackdrop.draws(of: frame)
        drawsCache = (frame, keep)
        return keep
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
    struct RHLEBackdropU { float4 picture; float4 blur; float4 shade; };
    struct RHLEBackdropOut { float4 pos [[position]]; };
    vertex RHLEBackdropOut rhle_backdrop_vs(uint vid [[vertex_id]]) {
        float2 p = float2(float((vid << 1) & 2), float(vid & 2));
        RHLEBackdropOut o; o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0); return o;
    }
    fragment float4 rhle_backdrop_fs(RHLEBackdropOut in [[stage_in]], constant RHLEBackdropU& u [[buffer(0)]],
                                     texture2d<float> art [[texture(0)]], sampler s [[sampler(0)]]) {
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
        guard config.highQuality, config.backdrop, !config.raceLayout, pass == .normal, width > 0, height > 0,
              Float(width) > Float(height) * 4 / 3 + 1, let keep = backdrop.draws(of: frame) else { return }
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
        drawFilter = { keep[$0] }
        backdrop.encoding = true
        encode(frame, into: enc, width: pw, height: height, vertices: vertices)
        backdrop.encoding = false
        config.aspect = aspect
        drawFilter = filter
        enc.endEncoding()
        guard let art = backdrop.art, let blit = cb.makeBlitCommandEncoder() else { return }
        blit.generateMipmaps(for: art)
        blit.endEncoding()
        backdrop.ready = (frame, width, height)
    }

    /// The sides of the target beyond the 4:3 picture, from the background updateBackdrop drew for this frame and size (encode,
    /// before the frame's draws).
    func encodeBackdropSides(_ frame: RHLEFrame, into enc: MTLRenderCommandEncoder, width: Int, height: Int) {
        guard !backdrop.encoding, pass == .normal, config.backdrop, let r = backdrop.ready, r.frame === frame,
              r.width == width, r.height == height, let art = backdrop.art,
              let ps = backdrop.pipeline(device: device, library: library, colorFormat: colorFormat, depthFormat: depthFormat,
                                         samples: sampleCount),
              let samp = sampler(modeS: 2, modeT: 2, linear: true, mip: true) else { return }
        let span = RHLERenderer.pictureSpan(width: width, height: height)
        var u = RHLEBackdropU()
        u.picture = SIMD4(span.x0, span.width, Float(height), Float(width))
        let blurLevel = min(max(log2(span.width / RHLEBackdrop.blurTexelsAcross), 0), Float(art.mipmapLevelCount - 1))
        u.blur = SIMD4(blurLevel, RHLEBackdrop.blurBand, 0, 0)
        u.shade = SIMD4(RHLEBackdrop.shadeNear, RHLEBackdrop.shadeFar, 0, 0)
        enc.setRenderPipelineState(ps)
        enc.setDepthStencilState(depthState(compare: false, update: false))
        enc.setDepthBias(0, slopeScale: 0, clamp: 0)
        enc.setFragmentBytes(&u, length: MemoryLayout<RHLEBackdropU>.stride, index: 0)
        enc.setFragmentTexture(art, index: 0)
        enc.setFragmentSamplerState(samp, index: 0)
        let left = Int(span.x0.rounded(.up)), right = Int((span.x0 + span.width).rounded(.down))
        for (x0, x1) in [(0, left), (right, width)] where x1 > x0 {
            enc.setScissorRect(MTLScissorRect(x: x0, y: 0, width: x1 - x0, height: height))
            enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        }
    }
}
