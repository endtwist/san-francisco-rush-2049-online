import Cocoa
import Metal
import MetalKit

class AppDelegate: NSObject, NSApplicationDelegate {
    var window: NSWindow!
    var mtkView: MTKView!
    var game: Game!
    var input: SimpleInputHandler!
    var overlay: MenuOverlay!
    
    func applicationDidFinishLaunching(_ aNotification: Notification) {
        NSLog("Rush2049: didFinishLaunching")
        NSApp.setActivationPolicy(.regular)
        NSApp.mainMenu = AppDelegate.makeMainMenu()
        
        // Create window
        let screen = NSScreen.main!
        let size = NSSize(width: min(1500, screen.visibleFrame.width - 40),
                          height: min(940, screen.visibleFrame.height - 40))
        let frame = NSRect(x: (screen.frame.width - size.width) / 2,
                          y: (screen.frame.height - size.height) / 2,
                          width: size.width,
                          height: size.height)
        
        window = NSWindow(contentRect: frame,
                         styleMask: [.titled, .closable, .miniaturizable, .resizable],
                         backing: .buffered,
                         defer: false)
        window.title = "San Francisco Rush 2049"
        window.backgroundColor = .black
        window.isOpaque = true
        
        // Create Metal view
        let device = MTLCreateSystemDefaultDevice()!
        mtkView = MTKView(frame: frame, device: device)
        mtkView.device = device
        mtkView.delegate = self
        mtkView.colorPixelFormat = .bgra8Unorm
        mtkView.depthStencilPixelFormat = .depth32Float
        mtkView.clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)
        mtkView.framebufferOnly = false          // in-app screenshots read the drawable back
        // display rate = the screen's (ProMotion 120 Hz): ticks are scheduled by wall time
        // (Game.update, 60 Hz sim) and the game frames are drawn blended (HLEView draw-time interpolation)
        mtkView.preferredFramesPerSecond = max(60, screen.maximumFramesPerSecond)
        // macOS 14+: the view is drawn from a display link of its own, whose target timestamp (when this refresh reaches the screen)
        // is the game's clock (Game.refreshTime): the fields granted follow the refreshes one for one. The main thread's callback time
        // wanders by a few ms around each refresh, and a field count from it gave some refreshes no field and the next two.
        if #available(macOS 14.0, *) {
            mtkView.isPaused = true
            mtkView.enableSetNeedsDisplay = false
            let link = mtkView.displayLink(target: self, selector: #selector(refresh(_:)))
            let fps = Float(max(60, screen.maximumFramesPerSecond))
            link.preferredFrameRateRange = CAFrameRateRange(minimum: 60, maximum: fps, preferred: fps)
            link.add(to: .main, forMode: .common)
        }
        Screenshotter.shared.view = mtkView
        
        window.contentView = mtkView

        // UI overlay (ROM menus / HUD) on top of the Metal view
        overlay = MenuOverlay(frame: mtkView.bounds)
        overlay.autoresizingMask = [.width, .height]
        Screenshotter.shared.overlay = overlay
        mtkView.addSubview(overlay)

        // Setup game
        input = SimpleInputHandler()
        game = Game()
        game.inputHandler = input
        game.uiOverlay = overlay
        
        // Show window
        window.orderFront(nil)
        window.makeKey()
        NSApp.activate(ignoringOtherApps: true)
        window.collectionBehavior.insert(.fullScreenPrimary)
        if AppSettings.fullScreen { window.toggleFullScreen(nil) }
        
        // Audio: decompiled MusyX engine (driven per tick by gcb) -> gamecore
        // high-level mixer -> CoreAudio (references/audio-musyx.md,  P5).
        AudioOutput.shared.start()

        // Start game loop
        game.run()
    }
    
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    /// The standard app menu. The app is built without a nib, so without this there is no Quit item and
    /// Cmd-Q (Hide, Minimize, Full Screen) does nothing.
    static func makeMainMenu() -> NSMenu {
        let name = "San Francisco Rush 2049"
        let main = NSMenu()
        let appItem = NSMenuItem(); main.addItem(appItem)
        let appMenu = NSMenu()
        appMenu.addItem(withTitle: "Hide \(name)", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        let others = appMenu.addItem(withTitle: "Hide Others", action: #selector(NSApplication.hideOtherApplications(_:)), keyEquivalent: "h")
        others.keyEquivalentModifierMask = [.command, .option]
        appMenu.addItem(withTitle: "Show All", action: #selector(NSApplication.unhideAllApplications(_:)), keyEquivalent: "")
        appMenu.addItem(.separator())
        appMenu.addItem(withTitle: "Quit \(name)", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        appItem.submenu = appMenu
        let viewItem = NSMenuItem(); main.addItem(viewItem)
        let viewMenu = NSMenu(title: "View")
        let hq = viewMenu.addItem(withTitle: "High Quality", action: #selector(AppDelegate.toggleHighQuality(_:)), keyEquivalent: "h")
        hq.keyEquivalentModifierMask = [.command, .shift]
        viewItem.submenu = viewMenu
        let winItem = NSMenuItem(); main.addItem(winItem)
        let winMenu = NSMenu(title: "Window")
        winMenu.addItem(withTitle: "Minimize", action: #selector(NSWindow.performMiniaturize(_:)), keyEquivalent: "m")
        let fs = winMenu.addItem(withTitle: "Enter Full Screen", action: #selector(NSWindow.toggleFullScreen(_:)), keyEquivalent: "f")
        fs.keyEquivalentModifierMask = [.command, .control]
        winItem.submenu = winMenu
        NSApp.windowsMenu = winMenu
        return main
    }

    /// View > High Quality: MSAA, anisotropic / trilinear filtering, real mip chains, longer view-side LOD and draw distances
    /// (AppSettings.highQuality). Kept in the user default HighQuality.
    @objc func toggleHighQuality(_ sender: NSMenuItem) {
        game.renderer.highQuality.toggle()
        UserDefaults.standard.set(game.renderer.highQuality, forKey: "HighQuality")
    }

    @objc func validateMenuItem(_ item: NSMenuItem) -> Bool {
        if item.action == #selector(toggleHighQuality(_:)) { item.state = game?.renderer.highQuality == true ? .on : .off }
        return true
    }

    func applicationWillTerminate(_ aNotification: Notification) {
        AudioOutput.shared.saveRecording()
        game.renderer.writePresentLog()
        game.quit()
    }
}

extension AppDelegate: MTKViewDelegate {
    @available(macOS 14.0, *)
    @objc func refresh(_ link: CADisplayLink) {
        game.refreshTime = link.targetTimestamp
        mtkView.draw()
    }

    func draw(in view: MTKView) {
        let t0 = CACurrentMediaTime()
        game.update()                       // reads held keys + key-down edges since the last frame
        input.update()                      // then clear the edges
        game.renderer.frameTimes.updateMs = (CACurrentMediaTime() - t0) * 1000
        game.renderer.frameTimes.fields = game.fieldsThisFrame
        game.renderer.render(view)
    }
    
    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {}
}

// Explicit entry point (no nib/Info.plist, so the delegate must be set manually)
let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.regular)
app.run()
