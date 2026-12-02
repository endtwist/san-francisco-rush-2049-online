// RenderHLE — the front end's 4:3 background extended across a wider target (high quality; NOT the N64's picture).
//
// The game draws its front-end screens for a 4:3 picture, which the renderer centres on a wider target (RHLEConfig.aspect).
// With high quality and a host-chosen style (RHLEConfig.backdrop), the sides are filled from the screen's own background art:
//
//  - the background: the run of texture rectangles that tiles the framebuffer (RHLEWidescreenBackdrop.draws), drawn alone into
//    a 4:3 picture of the target's height (updateBackdrop, before the frame's pass; mipmapped);
//  - tiled (the menus' circuit board): each side shows copies of the picture's edge band laid outward, each overlapping the one
//    before and cross-faded in over it, the first over the picture's edge mirrored (continuous there): no seam, no hard cut;
//  - blurred (the title's skyline): each side shows the picture's edge columns stretched across it, heavily blurred (a coarse
//    mip level, then a 9 x 9 Gaussian of taps over it) and darkened toward the target's edge.
//
// The 4:3 picture itself, the menu's elements and the 3D are drawn as before, over the sides. Off (high quality off, a 4:3
// target, the race layout, no style, no full-screen background): nothing is drawn and the frame is the same.

import Foundation
import Metal
import simd

/// How the host wants the sides of a front-end screen filled (high quality, a target wider than 4:3).
public enum RHLEBackdropStyle: Int {
    case none = 0
    /// The background continued outward: mirrored, cross-faded into repeated copies (the menus).
    case tiled = 1
    /// The background's edges stretched, blurred and darkened (the title screen).
    case blurred = 2
}

/// The uniforms of rhle_backdrop_fs (buffer 0).
struct RHLEBackdropU {
    var picture = SIMD4<Float>()   // the 4:3 picture's left edge and width on the target, the target's height and width (px)
    var style = SIMD4<Float>()     // style (1 tiled, 2 blurred), blur mip level, seam cross-fade width, edge band (picture widths)
    var shade = SIMD4<Float>()     // blurred: brightness at the picture's edge, at the target's edge
}

final class RHLEBackdrop {
    /// Tiled: the band of the picture's edge the sides are made of, in picture widths: narrower than the space between the
    /// picture's edge and a centred emblem in its art (the menus' circle starts about a fifth of the way in).
    static let tileBand: Float = 0.20
    /// Tiled: the overlap of neighbouring copies of the band (and of the first with the mirrored edge), cross-faded, in picture widths.
    static let seamFade: Float = 0.05
    /// Blurred: the band of the picture's edge stretched across a side, in picture widths.
    static let blurBand: Float = 0.10
    /// Blurred: the blur's mip level is the one about this many texels across the picture.
    static let blurTexelsAcross: Float = 64
    /// Blurred: the sides' brightness next to the picture and at the target's edge.
    static let shadeNear: Float = 0.50, shadeFar: Float = 0.28

    /// The 4:3 background picture (mipmapped), its multisampled colour and depth targets.
    private(set) var art: MTLTexture?
    private var drawTarget: MTLTexture?
    private var depth: MTLTexture?
    private var samples = 0
    private var pipelineState: MTLRenderPipelineState?
    private var pipelineSamples = 0
    /// The background draws of the last frame looked at.
    private var drawsCache: (frame: RHLEFrame, keep: [Bool]?, title: Bool)?
    /// The frame and target size `art` was drawn for (nil: nothing to draw).
    var ready: (frame: RHLEFrame, width: Int, height: Int)?
    /// True while the background is encoded into `art` (the renderer's encode draws no sides then).
    var encoding = false

    func draws(of frame: RHLEFrame) -> [Bool]? {
        if let c = drawsCache, c.frame === frame { return c.keep }
        let keep = RHLEWidescreenBackdrop.draws(of: frame)
        drawsCache = (frame, keep, keep.map { RHLEWidescreenBackdrop.isTitleArt(frame, keep: $0) } ?? false)
        return keep
    }

    /// The style the sides of `frame` are drawn in: the host's, except that a background of the title screen's art is blurred.
    func style(of frame: RHLEFrame, host: RHLEBackdropStyle) -> RHLEBackdropStyle {
        guard host != .none else { return .none }
        _ = draws(of: frame)
        return drawsCache?.title == true ? .blurred : host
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
    struct RHLEBackdropU { float4 picture; float4 style; float4 shade; };
    struct RHLEBackdropOut { float4 pos [[position]]; };
    vertex RHLEBackdropOut rhle_backdrop_vs(uint vid [[vertex_id]]) {
        float2 p = float2(float((vid << 1) & 2), float(vid & 2));
        RHLEBackdropOut o; o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0); return o;
    }
    fragment float4 rhle_backdrop_fs(RHLEBackdropOut in [[stage_in]], constant RHLEBackdropU& u [[buffer(0)]],
                                     texture2d<float> art [[texture(0)]], sampler s [[sampler(0)]]) {
        float p = (in.pos.x - u.picture.x) / u.picture.y;   // picture widths from the picture's left edge
        float v = in.pos.y / u.picture.z;
        bool left = p < 0.0;
        float band = u.style.w;
        if (u.style.x < 1.5) {
            // copies of the picture's edge band laid outward, each overlapping the one before by the cross-fade width and faded
            // in over it; the first fades in over the picture's edge mirrored (continuous at the picture's edge)
            float fade = u.style.z, period = band - fade;
            float d = left ? -p : p - 1.0;                     // picture widths beyond the picture's edge
            float copy = floor(d / period), local = d - copy * period;
            float here = band - local;                         // this copy's column (picture widths in from the edge)
            float before = copy < 0.5 ? local : fade - local;  // the mirrored edge, or the copy before
            float2 a = float2(left ? here : 1.0 - here, v), b = float2(left ? before : 1.0 - before, v);
            float w = smoothstep(0.0, fade, local);
            return float4(mix(art.sample(s, b, level(0.0)).rgb, art.sample(s, a, level(0.0)).rgb, w), 1.0);
        }
        // the edge band stretched across the side (mirrored at the picture's edge), blurred, darkened outward
        float sideWidth = left ? u.picture.x / u.picture.y : (u.picture.w - u.picture.x - u.picture.y) / u.picture.y;
        float t = clamp((left ? -p : p - 1.0) / max(sideWidth, 1e-4), 0.0, 1.0);
        float x = left ? t * band : 1.0 - t * band;
        float lv = u.style.y;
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
        guard config.highQuality, config.backdrop != .none, !config.raceLayout, pass == .normal, width > 0, height > 0,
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
        guard !backdrop.encoding, pass == .normal, config.backdrop != .none, let r = backdrop.ready, r.frame === frame,
              r.width == width, r.height == height, let art = backdrop.art,
              let ps = backdrop.pipeline(device: device, library: library, colorFormat: colorFormat, depthFormat: depthFormat,
                                         samples: sampleCount),
              let samp = sampler(modeS: 2, modeT: 2, linear: true, mip: true) else { return }
        let span = RHLERenderer.pictureSpan(width: width, height: height)
        var u = RHLEBackdropU()
        u.picture = SIMD4(span.x0, span.width, Float(height), Float(width))
        let blurLevel = min(max(log2(span.width / RHLEBackdrop.blurTexelsAcross), 0), Float(art.mipmapLevelCount - 1))
        let style = backdrop.style(of: frame, host: config.backdrop)
        u.style = SIMD4(Float(style.rawValue), blurLevel, RHLEBackdrop.seamFade, style == .tiled ? RHLEBackdrop.tileBand : RHLEBackdrop.blurBand)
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
