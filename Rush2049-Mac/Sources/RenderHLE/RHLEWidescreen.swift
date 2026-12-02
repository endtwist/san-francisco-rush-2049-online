// RenderHLE — widescreen layout of a race frame (high quality; NOT the N64's layout).
//
// The game draws for a 4:3 framebuffer. Without a layout the renderer squeezes every draw around the target's centre
// (RHLEConfig.aspect): the 3D of a full-screen view fills the wider target (the interpreter's widened clip lets the
// geometry outside 4:3 through), and the 2D stays a centred 4:3 picture. That is right for the menus. In a race the
// HUD belongs at the screen edges and split-screen views should share the extra width, so RHLEWidescreenLayout moves
// draws horizontally, per draw, in target pixels (never scaled: nothing is stretched):
//
//  - views: the scissor rectangles of the frame's 3D draws (one per player view). The framebuffer's x axis is cut at
//    every view edge; a column that some view covers is a 3D column and the extra width (target width minus the 4:3
//    picture's) is shared out among the 3D columns by their size; a column no view covers (the 2-player logo panel,
//    the 2-pixel borders) keeps its 4:3 width. Each view is drawn centred in its widened column range, at the same
//    scale, so it shows more on both sides; its scissor is the widened range.
//  - HUD: the screen-space draws (texture / fill rectangles, and the 3D icons the HUD places just in front of the
//    camera, w < 48: the coins of the race and stunt HUD, the battle score coins) are grouped into elements (draws
//    whose boxes touch), each element is given to the view (or else the column) its centre lies in, and anchored by
//    the third of that container it sits in: left third to the container's left edge, right third to its right edge,
//    the middle third to its centre. A fill rectangle across the whole framebuffer (a fade) covers the whole target.
//
// Only the race states use it (the host sets RHLEConfig.raceLayout): a menu with a 3D model (car select) keeps the
// centred 4:3 picture. Off (or a 4:3 target): every draw is drawn as before.

import Foundation
import simd

struct RHLEWidescreenLayout {
    /// Horizontal placement of one draw in NDC: x' = x * scale + offset (`scale` nil: the centred 4:3 squeeze); `scissorX` = the
    /// draw's scissor x range in target pixels (nil: the usual mapping).
    struct Placement {
        var scale: Float? = nil
        var offset: Float = 0
        var scissorX: (Float, Float)? = nil
    }

    private(set) var placements: [Placement]
    /// The widest view relative to its 4:3 width: the interpreter must clip x at least this wide (gcb_hle_set_aspect).
    private(set) var maxViewWidening: Float = 1

    /// Draws placed just in front of the camera (the HUD's 3D icons sit at w ~ 32; the player's car at w > 200).
    static let iconMaxW: Float = 48

    struct Box { var x0: Float, y0: Float, x1: Float, y1: Float
        var cx: Float { (x0 + x1) / 2 }
        var cy: Float { (y0 + y1) / 2 }
        func touches(_ o: Box, gap: Float) -> Bool { x0 - gap <= o.x1 && o.x0 - gap <= x1 && y0 - gap <= o.y1 && o.y0 - gap <= y1 }
        func contains(x: Float, y: Float) -> Bool { x >= x0 && x <= x1 && y >= y0 && y <= y1 }
    }

    /// A horizontal range of the framebuffer and where it goes on the target.
    struct Column { var fb0: Float, fb1: Float, t0: Float, t1: Float }

    /// nil: nothing to lay out (no 3D view, or a target no wider than 4:3).
    init?(frame f: RHLEFrame, width: Int, height: Int, squeeze: Float) {
        guard squeeze < 0.999, f.fbW > 0, f.fbH > 0, !f.draws.isEmpty else { return nil }
        let W = Float(f.fbW), H = Float(f.fbH)
        let tw = Float(width)
        let s = tw / W * squeeze                              // target px per framebuffer px (both axes keep the 4:3 scale)
        func base(_ x: Float) -> Float { tw / 2 + (x - W / 2) * s }   // the centred 4:3 picture
        // framebuffer boxes of the draws; screen-space draws
        let stride = RHLEFrame.vertexStride
        var boxes = [Box?](repeating: nil, count: f.draws.count)
        var screenSpace = [Bool](repeating: false, count: f.draws.count)
        f.vertexData.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            for (i, d) in f.draws.enumerated() where d.n > 0 && d.first + d.n <= f.vertexCount {
                var b = Box(x0: .infinity, y0: .infinity, x1: -.infinity, y1: -.infinity)
                var wMin = Float.infinity, wMax = -Float.infinity
                for v in d.first..<(d.first + d.n) {
                    let p = raw.baseAddress!.advanced(by: v * stride).assumingMemoryBound(to: Float.self)
                    let w = p[3]
                    wMin = min(wMin, w); wMax = max(wMax, w)
                    guard w > 0 else { continue }
                    let x = (p[0] / w + 1) * W / 2, y = (1 - p[1] / w) * H / 2
                    b.x0 = min(b.x0, x); b.x1 = max(b.x1, x); b.y0 = min(b.y0, y); b.y1 = max(b.y1, y)
                }
                guard b.x0 <= b.x1 else { continue }
                boxes[i] = b
                screenSpace[i] = d.kind != 0 || (wMin > 0 && wMax < RHLEWidescreenLayout.iconMaxW && b.x1 - b.x0 < W / 8)
            }
        }
        // views: the scissors of the 3D draws
        func scissorBox(_ d: RHLEDraw) -> Box {
            Box(x0: Float(d.scissor[0]) / 4, y0: Float(d.scissor[1]) / 4, x1: Float(d.scissor[2]) / 4, y1: Float(d.scissor[3]) / 4)
        }
        var views: [Box] = []
        for (i, d) in f.draws.enumerated() where d.kind == 0 && boxes[i] != nil && !screenSpace[i] {
            let b = scissorBox(d)
            if b.x1 > b.x0, b.y1 > b.y0, !views.contains(where: { $0.x0 == b.x0 && $0.x1 == b.x1 && $0.y0 == b.y0 && $0.y1 == b.y1 }) {
                views.append(b)
            }
        }
        guard !views.isEmpty else { return nil }
        // columns: cut at every view edge; the extra width goes to the columns a view covers, by their size
        var cuts = Set<Float>([0, W])
        for v in views { cuts.insert(max(0, min(W, v.x0))); cuts.insert(max(0, min(W, v.x1))) }
        let xs = cuts.sorted()
        var columns: [Column] = []
        var covered: [Bool] = []
        for k in 0..<(xs.count - 1) {
            let a = xs[k], b = xs[k + 1], mid = (a + b) / 2
            columns.append(Column(fb0: a, fb1: b, t0: 0, t1: 0))
            covered.append(views.contains { mid > $0.x0 && mid < $0.x1 })
        }
        let extra = tw - W * s
        let coveredWidth = zip(columns, covered).reduce(Float(0)) { $0 + ($1.1 ? $1.0.fb1 - $1.0.fb0 : 0) }
        guard coveredWidth > 0 else { return nil }
        var t: Float = 0
        for k in columns.indices {
            let w = columns[k].fb1 - columns[k].fb0
            columns[k].t0 = t
            t += w * s + (covered[k] ? extra * w / coveredWidth : 0)
            columns[k].t1 = t
        }
        func target(_ x: Float) -> Float {   // a framebuffer x on a column edge -> target x
            if let c = columns.first(where: { abs($0.fb0 - x) < 0.01 }) { return c.t0 }
            if let c = columns.first(where: { abs($0.fb1 - x) < 0.01 }) { return c.t1 }
            guard let c = columns.first(where: { x >= $0.fb0 && x <= $0.fb1 }) else { return base(x) }
            return c.t0 + (x - c.fb0) / max(c.fb1 - c.fb0, 1e-3) * (c.t1 - c.t0)
        }
        // a container (a view, or a column): its framebuffer x range and target x range
        struct Container { var fb0: Float, fb1: Float, t0: Float, t1: Float }
        let viewTargets = views.map { v in Container(fb0: v.x0, fb1: v.x1, t0: target(max(0, min(W, v.x0))), t1: target(max(0, min(W, v.x1)))) }
        for c in viewTargets {
            maxViewWidening = max(maxViewWidening, (c.t1 - c.t0) / max((c.fb1 - c.fb0) * s, 1e-3))
        }
        func centreShift(_ c: Container) -> Float { (c.t0 + c.t1) / 2 - base((c.fb0 + c.fb1) / 2) }
        func anchoredShift(_ c: Container, _ b: Box) -> Float {
            let third = (c.fb1 - c.fb0) / 3
            if b.cx < c.fb0 + third { return c.t0 - base(c.fb0) }
            if b.cx > c.fb1 - third { return c.t1 - base(c.fb1) }
            return centreShift(c)
        }
        func container(of b: Box) -> Container {
            if let k = views.firstIndex(where: { $0.contains(x: b.cx, y: b.cy) }) { return viewTargets[k] }
            if let col = columns.first(where: { b.cx >= $0.fb0 && b.cx <= $0.fb1 }) {
                return Container(fb0: col.fb0, fb1: col.fb1, t0: col.t0, t1: col.t1)
            }
            return Container(fb0: 0, fb1: W, t0: 0, t1: tw)
        }
        var out = [Placement](repeating: Placement(), count: f.draws.count)
        // 3D draws: their view's centre shift and widened scissor
        for (i, d) in f.draws.enumerated() where d.kind == 0 && !screenSpace[i] {
            let sb = scissorBox(d)
            guard let k = views.firstIndex(where: { $0.x0 == sb.x0 && $0.x1 == sb.x1 && $0.y0 == sb.y0 && $0.y1 == sb.y1 }) else { continue }
            let c = viewTargets[k]
            out[i].offset = centreShift(c) * 2 / tw
            out[i].scissorX = (c.t0, c.t1)
        }
        // HUD: elements of touching screen-space draws, each anchored in its container
        var hud: [Int] = []
        for i in f.draws.indices where screenSpace[i] {
            guard let b = boxes[i] else { continue }
            let d = f.draws[i]
            // a fill across the framebuffer (clear, fade, a split-screen divider) or across a column outside the views (the
            // split-screen panel's background): a solid colour, stretched over the same range of the target
            let acrossFramebuffer = b.x0 <= 0.5 && b.x1 >= W - 0.5
            if d.kind == 2, let col = columns.first(where: { b.cx >= $0.fb0 && b.cx <= $0.fb1 }),
               acrossFramebuffer || (!views.contains(where: { $0.contains(x: b.cx, y: b.cy) }) && b.x0 <= col.fb0 + 2 && b.x1 >= col.fb1 - 2) {
                let t0 = acrossFramebuffer ? 0 : target(b.x0), t1 = acrossFramebuffer ? tw : target(b.x1)
                let r = (t1 - t0) / max(b.x1 - b.x0, 1e-3)
                out[i].scale = W * r / tw
                out[i].offset = 2 * (t0 + (W / 2 - b.x0) * r) / tw - 1
                continue
            }
            hud.append(i)
        }
        // a draw nearly as wide as the framebuffer (a full-screen overlay) is an element of its own: grouped, it would join
        // every element under it
        let wide = hud.map { boxes[$0]!.x1 - boxes[$0]!.x0 > W * 0.9 }
        var parent = Array(0..<hud.count)
        func root(_ a: Int) -> Int { var a = a; while parent[a] != a { parent[a] = parent[parent[a]]; a = parent[a] }; return a }
        for a in 0..<hud.count where !wide[a] {
            for b in (a + 1)..<max(a + 1, hud.count) where !wide[b] && boxes[hud[a]]!.touches(boxes[hud[b]]!, gap: 2) {
                let ra = root(a), rb = root(b)
                if ra != rb { parent[rb] = ra }
            }
        }
        var elements: [Int: Box] = [:]
        for a in 0..<hud.count {
            let b = boxes[hud[a]]!, r = root(a)
            if var e = elements[r] { e.x0 = min(e.x0, b.x0); e.y0 = min(e.y0, b.y0); e.x1 = max(e.x1, b.x1); e.y1 = max(e.y1, b.y1); elements[r] = e }
            else { elements[r] = b }
        }
        for a in 0..<hud.count {
            let e = elements[root(a)]!
            let i = hud[a]
            out[i].offset = anchoredShift(container(of: e), e) * 2 / tw
            // a screen-space draw scissored to a view (the 3D icons) keeps that view's widened scissor
            let sb = scissorBox(f.draws[i])
            if let k = views.firstIndex(where: { $0.x0 == sb.x0 && $0.x1 == sb.x1 && $0.y0 == sb.y0 && $0.y1 == sb.y1 }) {
                out[i].scissorX = (viewTargets[k].t0, viewTargets[k].t1)
            }
        }
        placements = out
    }
}

// MARK: - the front end's 4:3 background on a wider target
//
// A front-end screen (the menus, the title) draws its background art as one run of texture rectangles that tile the whole
// framebuffer: strips of the same render state, side by side, none overlapping (the menus' circuit board: 256 x 8 strips and a
// 64-texel column of 64 x 32 blocks; the title's skyline the same way). The menus draw it over a layer of their own: four
// quadrants of one render state that cover the framebuffer and write no depth (the emblem in the middle and the blue glow around
// it). The menu's own elements (buttons, text, the 3D) are other draws. RHLEBackdrop draws the background alone into a 4:3
// picture and extends it across the target's sides.

enum RHLEWidescreenBackdrop {
    /// The draws of `frame` that make its full-screen background: the first run of consecutive texture rectangles with one render
    /// state that tile the framebuffer (their areas add up to it; none overlaps another or leaves it), the runs before it that tile
    /// the framebuffer (clipped to it) without writing depth (the layers under it), and the full-framebuffer fills before it (the
    /// colour and depth clears). nil: the frame has no such background.
    static func draws(of f: RHLEFrame) -> [Bool]? {
        guard f.fbW > 0, f.fbH > 0, !f.draws.isEmpty else { return nil }
        typealias Box = RHLEWidescreenLayout.Box
        let W = Float(f.fbW), H = Float(f.fbH)
        let edge: Float = 0.5                 // framebuffer px of slack at the frame's edges and between neighbours
        let boxes: [Box?] = f.vertexData.withUnsafeBytes { raw in
            f.draws.map { d -> Box? in
                guard d.n > 0, d.first + d.n <= f.vertexCount else { return nil }
                var b = Box(x0: .infinity, y0: .infinity, x1: -.infinity, y1: -.infinity)
                for v in d.first..<(d.first + d.n) {
                    let p = raw.baseAddress!.advanced(by: v * RHLEFrame.vertexStride).assumingMemoryBound(to: Float.self)
                    guard p[3] > 0 else { return nil }
                    let x = (p[0] / p[3] + 1) * W / 2, y = (1 - p[1] / p[3]) * H / 2
                    b.x0 = min(b.x0, x); b.x1 = max(b.x1, x); b.y0 = min(b.y0, y); b.y1 = max(b.y1, y)
                }
                return b
            }
        }
        func inside(_ b: Box) -> Bool { b.x0 >= -edge && b.y0 >= -edge && b.x1 <= W + edge && b.y1 <= H + edge }
        func clipped(_ b: Box) -> Box { Box(x0: max(b.x0, 0), y0: max(b.y0, 0), x1: min(b.x1, W), y1: min(b.y1, H)) }
        func overlap(_ a: Box, _ b: Box) -> Bool { min(a.x1, b.x1) - max(a.x0, b.x0) > edge && min(a.y1, b.y1) - max(a.y0, b.y0) > edge }
        func sameState(_ a: RHLEDraw, _ b: RHLEDraw) -> Bool { a.omH == b.omH && a.omL == b.omL && a.combW0 == b.combW0 && a.combW1 == b.combW1 }
        /// The end of the run of draws from `i` (with `i`'s render state, each accepted by `fits`, their boxes clipped to the frame
        /// not overlapping) once their areas add up to the framebuffer; nil: the run ends first.
        func tilingRun(from i: Int, fits: (Int) -> Bool) -> Int? {
            var run: [Box] = [], area: Float = 0
            var j = i
            while area < W * H * 0.995, j < f.draws.count, fits(j), sameState(f.draws[j], f.draws[i]), let b = boxes[j].map(clipped),
                  b.x1 > b.x0, b.y1 > b.y0, !run.contains(where: { overlap($0, b) }) {
                run.append(b)
                area += (b.x1 - b.x0) * (b.y1 - b.y0)
                j += 1
            }
            return area >= W * H * 0.995 ? j : nil
        }
        var i = 0
        while i < f.draws.count {
            let rect = { (k: Int) in f.draws[k].kind == 1 && boxes[k].map(inside) == true }
            guard rect(i) else { i += 1; continue }
            guard let end = tilingRun(from: i, fits: rect) else { i += 1; continue }
            var keep = [Bool](repeating: false, count: f.draws.count)
            for k in i..<end { keep[k] = true }
            var k = 0
            while k < i {   // under it: the clears, the layers that tile the frame without writing depth
                let d = f.draws[k]
                if d.kind == 2, let b = boxes[k], b.x0 <= edge, b.y0 <= edge, b.x1 >= W - edge, b.y1 >= H - edge { keep[k] = true; k += 1; continue }
                let layer = { (n: Int) in n < i && f.draws[n].omL & 0x20 == 0 }   // Z_UPD off
                if layer(k), let e = tilingRun(from: k, fits: layer) { for n in k..<e { keep[n] = true }; k = e } else { k += 1 }
            }
            return keep
        }
        return nil
    }

    /// The title screen's art: the texture keys of its strips (RUSH_SPLASH_A / RUSH_SPLASH_B of resource 54;
    /// tools/content/screens/screens_textures.json). A background drawn from them is the title's, whatever the game state says.
    static let titleArtKeys: Set<UInt64> = [
        0x0B3839AC25079DB5, 0x0C5F436DDD842477, 0x12401FFC43E94C68, 0x12FD734CF7E933A3, 0x1535507EB4D79425,
        0x15574535DFE7E4F6, 0x16C9C5A9399242CE, 0x210ACB1A49C305B7, 0x22E45E1165D53B7D, 0x2A1B5C253A2AF5EA,
        0x33BE679471657618, 0x35A9644756C6C914, 0x53A49457F98E9ADF, 0x5BE24AEA31E15B38, 0x77BA3FF4D7A644D5,
        0x7D7FFAB5F5C5E9E1, 0x7D99D4A93E057157, 0x83305B308780E9FD, 0x8525BFFB9D2A365B, 0x89C5EACF33C1BF88,
        0x91135C43FB467555, 0x92AF9DDCDBDA3FD1, 0x9423208C89BB37EE, 0x9BA68541CECC0BA4, 0xA993E5C4C4D931A5,
        0xB3523708BA84BDA2, 0xBCBA62BC2CA9A4B3, 0xBDB3C1C75AF597A8, 0xC3D463EAC952C088, 0xC5A0ECB2FB1D46B4,
        0xCFF5ACA93132192C, 0xD952D508A40397E6, 0xFA396C00382D16B8, 0xFAF26DEE30BADC91, 0xFBB7249F254C5B7B
    ]

    /// Whether the background draws `keep` of `frame` sample the title screen's art.
    static func isTitleArt(_ f: RHLEFrame, keep: [Bool]) -> Bool {
        f.draws.indices.contains { i in
            keep[i] && f.draws[i].kind == 1 && f.draws[i].tex.contains { $0 >= 0 && $0 < f.textures.count && titleArtKeys.contains(f.textures[$0].key) }
        }
    }
}
