import Foundation

// MARK: - App settings for the optional, non-original extras
//
// Off by default (except "Unlock all", on in this version); with every option off the game behaves as the ROM does.
// Each option is read from the environment first, then from the user defaults
// of the app (`defaults write Rush2049 <key> -bool YES`).
enum AppSettings {
    private static func flag(env: String, key: String) -> Bool {
        if let e = ProcessInfo.processInfo.environment[env] { return e == "1" }
        return UserDefaults.standard.bool(forKey: key)
    }

    /// "Show EXIT GAME" (NOT original behaviour): the MAIN MENU's hidden row 9 is
    /// enabled and selecting it quits to the desktop (gcb_set_exit_game_option).
    /// The game's own main menu runs on the boot path (the default app run; not the RUSH_VENUE quick start).
    /// RUSH_SHOW_EXIT_GAME=1, or the user default ShowExitGame.
    static var showExitGame: Bool { flag(env: "RUSH_SHOW_EXIT_GAME", key: "ShowExitGame") }

    /// "Online" (NEW, NOT original behaviour; references/front-end-screens.md): the MAIN MENU's hidden row 5 becomes
    /// ONLINE and opens the online screens (ONLINE / BROWSE ROOMS / CREATE ROOM / ROOM LOBBY /
    /// RACE RESULTS), drawn by the game's own menu code. Their data comes from the demo provider, or from a local lobby
    /// with RUSH_ONLINE_LOBBY=http://127.0.0.1:8787 (the native development bridge, gcb_online.h).
    /// Boot path only. RUSH_ONLINE=1, or the user default Online.
    static var online: Bool { flag(env: "RUSH_ONLINE", key: "Online") }

    /// "Unlock all" (NEW, NOT original behaviour; references/unlocks-and-cheats.md): every track, stunt arena, OBSTACLE, battle
    /// arena, car, circuit and car part is available from the start, through the game's own ALL CARS /
    /// ALL TRACKS / ALL PARTS cheat switches, and the CHEATS menu is there with every cheat revealed (gcb_set_unlock_all_option).
    /// Nothing of it is saved on the Controller Pak. Boot path only.
    /// ON BY DEFAULT in this (online) version: RUSH_UNLOCK_ALL=0, or `defaults write Rush2049 UnlockAll -bool NO`, turns it off.
    static var unlockAll: Bool {
        if let e = ProcessInfo.processInfo.environment["RUSH_UNLOCK_ALL"] { return e != "0" }
        if UserDefaults.standard.object(forKey: "UnlockAll") != nil { return UserDefaults.standard.bool(forKey: "UnlockAll") }
        return true
    }

    /// "Texture pack" (NEW, NOT original art): a folder whose textures/<KEY>.png (and textures/aliases.json)
    /// replace the game's textures, and whose models/<OBJ>[_LOD<n>][@paint<k>].glb replace objects (the car bodies), before the resources folder's, e.g. the high-resolution pack that
    /// tools/remaster/build_pack.sh builds from the user's own arcade / Dreamcast discs. View only.
    /// RUSH_PACK=/path/to/pack (empty or 0 = off), or the user default Pack (a path), else the pack the resources folder carries
    /// (Resources/pack, the one this repository ships).
    static var pack: URL? {
        let shipped = ResourceFolder.url.appendingPathComponent("pack")
        let shippedPath = FileManager.default.fileExists(atPath: shipped.appendingPathComponent("textures").path) ? shipped.path : ""
        let path = ProcessInfo.processInfo.environment["RUSH_PACK"] ?? UserDefaults.standard.string(forKey: "Pack") ?? shippedPath
        guard !path.isEmpty, path != "0" else { return nil }
        let url = URL(fileURLWithPath: (path as NSString).expandingTildeInPath)
        var isDir: ObjCBool = false
        let hasFolder = ["textures", "models"].contains { FileManager.default.fileExists(atPath: url.appendingPathComponent($0).path, isDirectory: &isDir) && isDir.boolValue }
        guard hasFolder else {
            FileHandle.standardError.write(Data("[texture pack] \(url.path) has no textures/ or models/ folder; not used\n".utf8))
            return nil
        }
        return url
    }

    /// "High quality" (NOT original look; view only): 4x MSAA, trilinear + 16x anisotropic filtering, CPU-built mip chains for every
    /// texture (a pack's N64 mip keys each sample their own level of the replacement), alpha-to-coverage cut-outs (RHLEConfig.highQuality),
    /// and the longer view-side LOD switch and draw distances (gcb_set_view_detail). Off reproduces the original output exactly.
    /// RUSH_HQ=1/0, else the user default HighQuality (View > High Quality), else on when a texture pack is loaded.
    static var highQuality: Bool {
        if let e = ProcessInfo.processInfo.environment["RUSH_HQ"] { return e == "1" }
        if UserDefaults.standard.object(forKey: "HighQuality") != nil { return UserDefaults.standard.bool(forKey: "HighQuality") }
        return pack != nil
    }

    /// "Look" (NOT original look; view only, high quality only): HDR glow with a filmic tone map and grade, car shadows from the sun,
    /// wet roads (screen-space reflections), TAA, motion blur, a FOV kick and camera shake on boost (RHLELook). RUSH_LOOK=1/0, else the
    /// user default Look, else on (with high quality).
    static var look: Bool {
        if let e = ProcessInfo.processInfo.environment["RUSH_LOOK"] { return e == "1" }
        if UserDefaults.standard.object(forKey: "Look") != nil { return UserDefaults.standard.bool(forKey: "Look") }
        return true
    }

    /// "Full screen": the window starts in full screen (Cmd-Ctrl-F toggles it at any time). In a window the system's compositor
    /// drops a refresh now and then (measured: a window that only clears missed 17 refreshes a minute on a 60 Hz display, the game
    /// as many; in full screen 0-2). RUSH_FULLSCREEN=1, or the user default FullScreen.
    static var fullScreen: Bool { flag(env: "RUSH_FULLSCREEN", key: "FullScreen") }
}
