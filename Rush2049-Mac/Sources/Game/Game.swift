import Foundation
import Cocoa
import MetalKit
import GameCoreBridge

// MARK: - Game
//
// The game's own power-on boot from the resources folder, its own start-up screens and menus, its own race load: the decompiled spine
// (gcb_boot_*, references/boot-and-threads.md). The host only feeds port-0 pad bytes (PadInput) and draws the game's frames (live renderer).
//
// Developer quick start: `RUSH_VENUE=<venue key | index> [RUSH_CAR=n]` runs the same boot; the game's own menus are driven by pad presses
// (gcb_boot_quickstart) up to the race load of that venue, then the host pads play it. Timing: one VI field per 1/60 s of wall time (fixed
// step 1 field/frame with RUSH_FIXEDSTEP=1, RUSH_SHOT or RUSH_AUTOPILOT, for reproducible runs).

enum GameState { case starting, boot }

/// the game's racing states (game state word 0x801174B4): 0x200000 = race frame before GO,
/// 0x400000 = in race ( rule 3, P5; tools/playable --modes), and no in-race panel up:
/// the state word stays 0x400000 while the pause menu is shown, so a paused race is told by the game's own
/// panel kind 0x801170FC (1 = pause menu, other nonzero = its sub-screens; the game freezes the race sim
/// while it is nonzero). A paused race counts as a menu for the keyboard mapping (references/input-and-controls.md bug 1).
func gameIsRacing() -> Bool {
    let gs = gcb_game_state()
    return (gs == 0x00200000 || gs == 0x00400000) && gcb_race_panel() == 0
}

class Game {
    var state: GameState = .starting
    var selectedCar = 0
    var selectedVenue = 0
    var startTime: TimeInterval = 0

    var renderer: Renderer
    var inputHandler: SimpleInputHandler?
    var uiOverlay: MenuOverlay?
    var ui = UIState()
    var running = true
    var paused = false
    let core = GameCore.shared
    let env = ProcessInfo.processInfo.environment
    var tickAccum: Double = 0
    var lastTick: CFTimeInterval = 0
    /// When the refresh being drawn reaches the screen (the display link's target timestamp; nil: the callback's own time)
    var refreshTime: CFTimeInterval?
    /// VI fields granted at the last display refresh (RUSH_PERF_LOG)
    private(set) var fieldsThisFrame = 0
    lazy var fixedStep: Bool = env["RUSH_FIXEDSTEP"] == "1" || env["RUSH_SHOT"] != nil || env["RUSH_AUTOPILOT"] == "1"

    /// RUSH_VENUE=<venue key (track1..6, battle1..8, stunt1..4, obstacle1) or index> [RUSH_CAR=<0..12>]: developer quick start
    let quickStart: Bool
    private var lapsApplied = false

    init() {
        renderer = Renderer()
        let e = ProcessInfo.processInfo.environment
        quickStart = e["RUSH_VENUE"] != nil
        if let v = e["RUSH_VENUE"] {
            if let i = Int(v), allVenues.indices.contains(i) { selectedVenue = i }
            else if let i = allVenues.firstIndex(where: { $0.key == v }) { selectedVenue = i }
        }
        if let c = e["RUSH_CAR"], let i = Int(c) { selectedCar = max(0, min(max(romCarNames.count, 1) - 1, i)) }
    }

    var bootScript: [(field: Int, buttons: UInt16, x: Int8, y: Int8, hold: Int)] = []

    func run() {
        startTime = CACurrentMediaTime()
        // pad script (tools/playable/scripts format: FIELD BUTTONS_HEX [X Y] [HOLD]) for unattended runs
        if let p = env["RUSH_BOOT_SCRIPT"], let txt = try? String(contentsOfFile: p, encoding: .utf8) {
            for line in txt.split(separator: "\n") {
                let code = line.split(separator: "#", maxSplits: 1, omittingEmptySubsequences: false).first ?? ""
                let f = code.split(whereSeparator: { $0 == " " || $0 == "\t" })
                guard f.count >= 2, let fl = Int(f[0]), let b = UInt16(f[1], radix: 16) else { continue }
                bootScript.append((fl, b, f.count > 2 ? Int8(f[2]) ?? 0 : 0, f.count > 3 ? Int8(f[3]) ?? 0 : 0, f.count > 4 ? Int(f[4]) ?? 0 : 0))
            }
        }
        state = .boot
        renderer.active = true
        renderer.syncBuild = fixedStep
        lastTick = refreshTime ?? CACurrentMediaTime()
        if quickStart {
            let v = allVenues[selectedVenue]
            // RUSH_DEV_CARS=<n> (dev, frame-time checks): a seat match of n cars (gcb_set_seat_match: one human, the rest drones)
            // RUSH_DEV_VIEWS=<k> (dev, split-screen frames): k local players (1-4), each with a view of its own, in a race of 6 cars,
            // or of 4 with four views: the game's own 4-player race. Six cars in four views overflow the frame's 3D display list on
            // track 2 (4000 commands, the N64's 32000 bytes; render_display_list writes past frame_dl[1] into the host's globals), a
            // race the game never sets up; RUSH_DEV_CARS still asks for any count.
            let views = env["RUSH_DEV_VIEWS"].flatMap({ Int32($0) }).map { max(1, min(4, $0)) } ?? 1
            if let n = env["RUSH_DEV_CARS"].flatMap({ Int32($0) }), n > 0 { gcb_set_seat_match(max(n, views), views, views, 0) }
            else if views > 1 { gcb_set_seat_match(views == 4 ? 4 : 6, views, views, 0) }
            gcb_boot_quickstart(Int32(v.index), Int32(selectedCar))
            core.aiEnabled = env["RUSH_AI"] != "0"
            FileHandle.standardError.write(Data("[boot] quick start: \(v.name), car \(selectedCar): the game's own menus driven by pad presses\n".utf8))
        }
        if AppSettings.showExitGame {   // optional extra, not original behaviour
            gcb_set_exit_game_option(1)
            FileHandle.standardError.write(Data("[boot] option Show EXIT GAME on (not original behaviour): MAIN MENU row 9 enabled, it quits to the desktop\n".utf8))
        }
        if AppSettings.online {         // NEW, not original behaviour
            gcb_set_online_option(1)
            // RUSH_ONLINE_LOBBY=http://127.0.0.1:8787 (and RUSH_ONLINE_NAME): the screens on a local lobby (cd online && npm run dev)
            // through the native development bridge; else the demo provider's made-up rooms
            if let lobby = env["RUSH_ONLINE_LOBBY"], gcb_online_use_lobby(lobby, env["RUSH_ONLINE_NAME"]) == 0 {
                FileHandle.standardError.write(Data("[boot] option Online on (NEW, not original behaviour): MAIN MENU row 5 ONLINE opens the online screens on the lobby \(lobby)\n".utf8))
            } else {
                FileHandle.standardError.write(Data("[boot] option Online on (NEW, not original behaviour): MAIN MENU row 5 ONLINE opens the online screens (demo rooms)\n".utf8))
            }
        }
        if env["RUSH_RECORDS_DEMO"] == "1" {   // NEW, development: made-up online boards in the records screens
            gcb_records_use_demo()
            FileHandle.standardError.write(Data("[boot] RUSH_RECORDS_DEMO=1 (NEW, development): the records screens show made-up online boards (R on a record page)\n".utf8))
        }
        if AppSettings.unlockAll {      // NEW, not original behaviour
            gcb_set_unlock_all_option(1)
            FileHandle.standardError.write(Data("[boot] option Unlock all on (NEW, not original behaviour): every track, arena, car and car part available (the game's ALL CARS / ALL TRACKS / ALL PARTS); nothing of it is saved\n".utf8))
        }
        // controller accessories: RUSH_PAK (default "1:mem": a Controller Pak in controller 1,
        // its 32 KB image in ~/Library/Application Support/Rush2049), before power-on.
        // The quick start's menu presses (gcb_boot_quickstart) assume a fresh profile: SELECT TRACK opens on the mode's first venue. A profile
        // on the saved pak opens it on the profile's track, so the presses land on another venue; the quick start therefore runs with no
        // accessory unless RUSH_PAK names one (as main's quick start, which never set up a pak).
        if quickStart && env["RUSH_PAK"] == nil {
            FileHandle.standardError.write(Data("[pak] quick start: no accessories (set RUSH_PAK for a pak)\n".utf8))
        } else {
            let pakDir = PadInput.dataFolder()
            _ = pakDir.withCString { gcb_pak_setup($0) }
        }
        let rc = gcb_boot_start(ResourceFolder.url.path)
        FileHandle.standardError.write(Data("[boot] gcb_boot_start(\(ResourceFolder.url.path)) = \(rc); script steps \(bootScript.count)\n".utf8))
    }

    /// Boot path: one VI field per 1/60 s tick (wall time; fixed step = 1 per frame).
    func updateBoot(held: Set<UInt16>) {
        if gcb_exit_game_requested() != 0 {   // the game ran EXIT GAME (option Show EXIT GAME)
            FileHandle.standardError.write(Data("[boot] EXIT GAME selected: quitting to the desktop\n".utf8))
            NSApp.terminate(nil); return
        }
        var ticks = 1
        if !fixedStep {
            // fields owed by wall time, rounded: the display callback lands a few ms early or late around each refresh, and truncating
            // turned that jitter into refreshes with no field and the next with two (the accumulator may run half a field ahead)
            let now = refreshTime ?? CACurrentMediaTime()
            tickAccum += min(max(now - lastTick, 0), 0.25)
            lastTick = now
            ticks = max(0, Int((tickAccum * 60).rounded()))
            tickAccum -= Double(ticks) / 60
        }
        fieldsThisFrame = ticks
        for _ in 0..<ticks {
            var pad = PadInput.shared.poll(keys: held, racing: gameIsRacing())
            var bi = GcbBootInfo(); gcb_boot_info(&bi)
            let f = Int(bi.granted)
            for st in bootScript where st.field <= f {
                if st.hold > 0 && f >= st.field + st.hold { pad.buttons = 0 } else { pad.buttons |= st.buttons }
                pad.sx = st.x; pad.sy = st.y
            }
            if quickStart {                                                   // developer quick start: test drivers (host pad input)
                if env["RUSH_AUTOGAS"] == "1" { pad.buttons |= N64Button.A }  // screenshots / soak runs
                if env["RUSH_AUTOPILOT"] == "1" {                             // steer along the game's road graph
                    pad.buttons |= N64Button.A
                    pad.sx = gcb_autopilot_stick(4)
                }
            }
            gcb_set_pad(0, pad.buttons, pad.sx, pad.sy)
            if fixedStep {   // reproducible runs: the game has run every granted field; the frame shown is the one it started before that field's retrace
                _ = gcb_boot_wait_field(Int(bi.granted), 2000)
                renderer.latchFrame()
            }
            devPaintCycle(field: f)
            devCamera(field: f)
            gcb_boot_tick()
            Rumble.shared.update(gcb_rumble(0) != 0)   // Rumble Pak motor -> controller haptics
            if quickStart && !lapsApplied && gcb_game_state() == 0x00200000 {
                lapsApplied = true
                if let l = env["RUSH_LAPS"], let n = Int(l), n > 0 { core.setLapsToWin(n) }   // the game's own laps option
            }
        }
    }
    /// Dev review of the paint-keyed car models (RUSH_DEV_PAINT_CYCLE=<first field>:<fields per paint>): from that field, car 0 is
    /// repainted with N64 paint colour 0, 1, ... 31 in turn (gcb_dev_paint). It changes game state: review runs with RUSH_SHOT only.
    private lazy var devPaint: (start: Int, every: Int)? = {
        let p = (env["RUSH_DEV_PAINT_CYCLE"] ?? "").split(separator: ":").compactMap { Int($0) }
        return p.count == 2 && p[1] > 0 ? (p[0], p[1]) : nil
    }()
    private var devPaintShown = -1
    /// RUSH_DEV_PAINT_TRIM=<field>:<second>:<third>: from that field car 0's second and third paint colours (stripes, trim) are these
    /// (with RUSH_DEV_PAINT_CYCLE, for every primary of the cycle). Review runs only.
    private lazy var devTrim: (field: Int, second: Int32, third: Int32)? = {
        let p = (env["RUSH_DEV_PAINT_TRIM"] ?? "").split(separator: ":").compactMap { Int($0) }
        return p.count == 3 ? (p[0], Int32(p[1]), Int32(p[2])) : nil
    }()
    private var devTrimApplied = false
    /// RUSH_DEV_FOG=<0..3> (dev, fog review frames): the SELECT TRACK screen's fog option, as if set there (held until the race starts,
    /// which reads it). Review runs only.
    private lazy var devFog: Int32? = env["RUSH_DEV_FOG"].flatMap { Int32($0) }
    private func devPaintCycle(field: Int) {
        if let level = devFog, gcb_game_state() & 0x0060_0000 == 0 { gcb_dev_fog_option(level) }
        if devPaint == nil, let t = devTrim, !devTrimApplied, field >= t.field, gcb_game_state() == 0x00400000 {
            devTrimApplied = true
            gcb_dev_paint(0, -1, t.second, t.third)
        }
        guard let p = devPaint, field >= p.start, gcb_game_state() == 0x00400000 else { return }   // racing: the car palettes exist
        let k = (field - p.start) / p.every % 32
        if k != devPaintShown {
            devPaintShown = k; gcb_dev_paint(0, Int32(k), devTrim?.second ?? -1, devTrim?.third ?? -1)
            FileHandle.standardError.write(Data(String(format: "[paint] field %d: car 0 paint %d (state %08x)\n", field, k, gcb_game_state()).utf8))
        }
    }
    /// Dev review of car models from around the car (RUSH_DEV_CAMERA=<field>:<view>): from that field of the race, the player's camera
    /// view is `view` (5: the finish camera's orbit, once around the car every 6 s). It changes game state: review runs with RUSH_SHOT only.
    private lazy var devCameraView: (field: Int, view: Int32)? = {
        let p = (env["RUSH_DEV_CAMERA"] ?? "").split(separator: ":").compactMap { Int($0) }
        return p.count == 2 ? (p[0], Int32(p[1])) : nil
    }()
    private var devCameraApplied = false
    private func devCamera(field: Int) {
        guard let c = devCameraView, !devCameraApplied, field >= c.field, gcb_game_state() & 0x00600000 != 0 else { return }
        devCameraApplied = true
        gcb_dev_camera_view(c.view)
        FileHandle.standardError.write(Data(String(format: "[camera] field %d: view %d\n", field, c.view).utf8))
    }
    func quit() { running = false }

    // MARK: frame

    func update() {
        if let q = env["RUSH_QUIT_AFTER"], let sec = Double(q), CACurrentMediaTime() - startTime > sec {
            NSApp.terminate(nil); return
        }
        let pressed = inputHandler?.pressedKeys ?? []
        let held = inputHandler?.currentKeys ?? []
        if state == .boot && quickStart {
            if pressed.contains(35) { paused.toggle() }                                        // P (quick start)
            if pressed.contains(4) { core.aiEnabled.toggle() }                                 // H: AI on/off
            if pressed.contains(97) { renderer.interpEnabled.toggle() }                        // F6: draw-time interpolation
        }
        if paused { return }
        switch state {
        case .starting: break
        case .boot: updateBoot(held: held)
        }
        syncUIState()
        uiOverlay?.update(ui)
        Screenshotter.shared.tick(game: self)
    }

    func syncUIState() {
        guard state == .boot else { return }
        ui.hleLabel = renderer.hleLabel ?? "HLE: waiting for the first gfx task"
        var bi = GcbBootInfo(); gcb_boot_info(&bi)
        ui.audioLabel = bi.audio_tasks > 0 ? "AUDIO: THE BOOTED GAME'S RSP AUDIO TASKS -> HIGH-LEVEL MIXER" : "AUDIO: RSP AUDIO TASKS -> HIGH-LEVEL MIXER; THE BOOTED GAME HAS POSTED NONE YET"
        let stubs = (0..<min(Int(bi.stubs), 4)).map { i in String(format: "%08X", withUnsafeBytes(of: bi.stub_addr) { $0.load(fromByteOffset: i * 4, as: UInt32.self) }) }
        ui.debugLine = String(format: "BOOT (game's own spine)  field %u  game frames %u  state %08X  gfx %ld  audio tasks %ld  stubs %d %@  %@",
                              bi.field, bi.frames, bi.state, bi.gfx_tasks, bi.audio_tasks, bi.stubs,
                              stubs.joined(separator: " "), AudioOutput.shared.status)
    }

    func togglePause() { paused.toggle() }
}

// MARK: - in-app screenshots (RUSH_SHOT=path.png RUSH_SHOT_FRAME=n [RUSH_SHOT_QUIT=1])

final class Screenshotter {
    static let shared = Screenshotter()
    var view: MTKView?
    var overlay: NSView?
    var pending: String? = nil
    private var pendingField = 0
    private var frames = 0
    private var shots: [(Int, String)] = []
    private var quitAfter = false

    init() {
        let e = ProcessInfo.processInfo.environment
        // RUSH_SHOT="120:/path/a.png,600:/path/b.png"
        if let s = e["RUSH_SHOT"] {
            shots = s.split(separator: ",").compactMap { part in
                let kv = part.split(separator: ":", maxSplits: 1)
                guard kv.count == 2, let f = Int(kv[0]) else { return nil }
                return (f, String(kv[1]))
            }
        }
        quitAfter = e["RUSH_SHOT_QUIT"] == "1"
    }

    func tick(game: Game) {
        frames += 1
        if let i = shots.firstIndex(where: { $0.0 == frames }) {
            pending = shots[i].1
            shots.remove(at: i)
            var bi = GcbBootInfo(); gcb_boot_info(&bi)
            pendingField = Int(bi.field)   // the VI field the game has reached: frames run ahead of it when the game thread lags
        }
    }

    /// Called after a frame is committed: read back the drawable + overlay.
    func capture(texture: MTLTexture, overlay: NSView) {
        guard let path = pending else { return }
        pending = nil
        let w = texture.width, h = texture.height
        var bytes = [UInt8](repeating: 0, count: w * h * 4)
        texture.getBytes(&bytes, bytesPerRow: w * 4, from: MTLRegionMake2D(0, 0, w, h), mipmapLevel: 0)
        let cs = CGColorSpaceCreateDeviceRGB()
        guard let ctx = CGContext(data: &bytes, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4, space: cs,
                                  bitmapInfo: CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)
        else { return }
        if let rep = overlay.bitmapImageRepForCachingDisplay(in: overlay.bounds) {
            overlay.cacheDisplay(in: overlay.bounds, to: rep)
            if let cg = rep.cgImage { ctx.draw(cg, in: CGRect(x: 0, y: 0, width: w, height: h)) }
        }
        guard let img = ctx.makeImage() else { return }
        let rep = NSBitmapImageRep(cgImage: img)
        try? rep.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: path))
        FileHandle.standardError.write(Data("[shot] \(path) frame \(frames) game field \(pendingField)\n".utf8))
        if quitAfter && shots.isEmpty { DispatchQueue.main.async { NSApp.terminate(nil) } }
    }
}
