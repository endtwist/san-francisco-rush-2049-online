import Foundation

// MARK: - App settings for the optional, non-original extras
//
// Off by default; with every option off the game behaves as the ROM does.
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
    /// ALL TRACKS / ALL PARTS cheat switches (gcb_set_unlock_all_option). Nothing of it is saved on the
    /// Controller Pak. Boot path only. RUSH_UNLOCK_ALL=1, or the user default UnlockAll.
    static var unlockAll: Bool { flag(env: "RUSH_UNLOCK_ALL", key: "UnlockAll") }

}
