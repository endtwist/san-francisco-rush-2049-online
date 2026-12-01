# San Francisco Rush 2049 — Mac app (gamecore)

The app runs **gamecore**: the game's own code on its native state, linked as `.gamecore/libgamecore_app.a`, which
`scripts/build_gamecore.sh` builds in place from `../game`. Swift feeds pad bytes (read by the game at its own pad read),
reads state and draws.

- The game boots from its own code on a host thread and runs its own frame loop; the host grants one VI field per 1/60 s
  (`gcb_boot_tick`). Its audio tasks go to the high-level mixer -> CoreAudio; its gfx tasks are the frames the HLE renderer shows.
- **Default (batch 12): the game boots from its own decompiled spine** (game/boot
  `boot_run` on a host thread: power-on, start-up screens, controller-pak notice,
  title, the game's own menus, SELECT TRACK / car select, race load), shown through
  the live renderer. There is no host-drawn front end any more (the old Swift title /
  MAIN MENU / START GAME / debug selector was removed).
- Developer quick start: `RUSH_VENUE=<key|index> [RUSH_CAR=n]` is the same boot; the game's
  own menus are driven by pad presses (`gcb_boot_quickstart`) up to the race load of that
  venue, then the host pads play it. Host keys there: **H** AI on/off, **P** pause.
- Rendering: one view, the game's own display lists (the gfx task the booted game's scheduler
  starts) through game/render + `Sources/RenderHLE`, with per-object model / texture
  replacement. The extracted-mesh stand-in view was
  removed (owner decision, ; ).
- Debug labels (renderer stats, audio path, boot debug line at the bottom): off by default;
  `RUSH_DEBUG_OVERLAY=1` starts with them on, F3 toggles them.
- Optional extras, NOT original behaviour, off by default:
  `RUSH_SHOW_EXIT_GAME=1` (or `defaults write Rush2049 ShowExitGame -bool YES`)
  enables the hidden MAIN MENU row EXIT GAME on the boot path, which quits to
  the desktop. `RUSH_ONLINE=1` (or `defaults write Rush2049 Online -bool YES`)
  turns MAIN MENU row 5 into ONLINE, which opens the planned online screens built on
  the game's own menu code (demo data, no networking yet; NEW, references/front-end-screens.md).
  "Unlock all" is ON by default in this version (NEW, references/unlocks-and-cheats.md): everything is available: every track,
  stunt arena, OBSTACLE, battle arena, car, circuit and car part, through the game's own ALL CARS / ALL TRACKS / ALL PARTS
  cheat switches, and the CHEATS menu with every cheat revealed (all of them off); nothing of it is saved on the Controller Pak.
  `RUSH_UNLOCK_ALL=0` (or `defaults write Rush2049 UnlockAll -bool NO`) turns it off. The Controller Pak manager (hold START from power-on) is the
  ROM's own but not reached by the port yet.
- Display: the view is drawn from a display link (macOS 14+) and the game is granted one VI field per refresh, counted from the
  link's target timestamp (two after a refresh the system dropped). `RUSH_FULLSCREEN=1` (or `defaults write Rush2049
  FullScreen -bool YES`) starts in full screen; Cmd-Ctrl-F toggles it. Measured (release build, track 1, 16 cars, 60 Hz
  display, 58 s of race): every drawable shown, on-glass intervals p50/p95/p99 16.67 ms; in a window the compositor drops
  12-23 refreshes a minute (a window that only clears drops as many), in full screen 0-2. The race's frames encode in
  0.9 ms (p99 1.8 ms with the full remaster pack), no mid-race refresh over 8 ms of encode; the first race frame makes about
  490 textures (16 ms with the pack).
- Frame-time logs (dev): `RUSH_PERF_LOG=<file>` one line per refresh: encode ms, callback gap ms, model build ms, Game.update
  ms, wait for the drawable ms, fields granted, textures made, replacement ms, replacements made. `RUSH_PRESENT_LOG=<file>`
  when each drawable reached the screen (written at exit). The callback gap wanders 14-19 ms around each refresh while the
  presents do not: most of a refresh is spent waiting for a drawable.
- Review runs (dev, they change game state): `RUSH_DEV_CAMERA=<field>:<view>` sets the player's camera view from that race field
  (5: the finish camera's orbit around the car); `RUSH_SHOT_FRAME=1` writes each RUSH_SHOT frame's packed draw list as
  `<shot>.frame/frame.rdlf` for `tools/render/rhle_render` (`--hq`, `--calls OBJ`). `RUSH_SMOOTH_CARS=all|none|CAR<n>,...`
  overrides which N64 car bodies high quality draws rounded (references/remaster-car-models.md "High quality").
- One resources folder: `Resources/` (README there). No ROM step at run time;
  `Resources/data` (cartridge data + code images, never committed) is written
  once by `tools/playable/make_resources.py Rush2049-Mac/Resources`.
- Venue starts: the game's own boot, menus and race load; no RAM snapshots, no start images.

```
./build.sh                           # gamecore lib (GC_BUILD_DIR, default /tmp/app-build) + swift build
swift run                            # power-on boot: the game's own screens and menus (default)
RUSH_VENUE=track2 swift run          # straight into a venue (track1..6, battle1..8, stunt1..4, obstacle1, or index 0..18)
RUSH_VENUE=track1 RUSH_CAR=5 RUSH_AUTOPILOT=1 swift run   # test driver
swift test                           # the booted game: quick start to the race, audio and gfx tasks, no faults
RUSH_BOOT_SCRIPT=../tools/playable/scripts/race.txt swift run   # boot with a scripted pad (tools/playable format)
RUSH_MEM=4 swift run                 # a console without the Expansion Pak (4 MB: the runner's --mem 4)
scripts/check_audio.sh               # menu music: app == native proof (step 3, the live app, now records the
                                     # booted game: start-up screens + title until START)
```

## Controls (port 1; host input only — the game decides what each N64 button does)

The keyboard and a game controller together produce **every** N64 button, so the
game's cheat codes can be entered. All held keys count in the
same frame (no key repeat), so "hold L+R+C-Up+C-Right, press Z" works by holding
Q + E + I + L and pressing Space. (Some keyboards cannot report many keys at once:
a hardware limit; a game controller avoids it.)

| N64 button | keyboard | game controller (extended gamepad) |
|---|---|---|
| analog stick | arrows / WASD (X and Y, full range; X ramps over ~0.15 s) | left stick |
| D-pad Up / Down / Left / Right | arrows / WASD (with the stick) | D-pad |
| A | X; **in a race also Up / W** (gas) | A, right trigger (gas) |
| B | Escape, Backspace; **in a race also Down / S** (brake) | B, left trigger (brake) |
| START | Return (or keypad Enter) | Menu |
| Z | Space, Z | Y |
| L | Q | L1 (left shoulder) |
| R | E (gear up in a race) | R1 (right shoulder) |
| C-Up | I | right stick up |
| C-Down | K (gear down in a race) | right stick down |
| C-Left | J (reverse in a race) | right stick left, X |
| C-Right | L | right stick right |

"In a race" = the game state word 0x801174B4 is 0x200000 (race frame before GO) or
0x400000 (racing); elsewhere (start-up screens, menus) Up / Down are only stick + D-pad.
In menus: arrows move (stick + D-pad), X sends A, Escape sends B, Return sends START; what each does on a screen is the game's own menu code.
Gas / brake / gear / reverse are what the player's control config in the game maps to A / B / R /
C-Down / C-Left; the host only produces pad bits (`Sources/Input/PadInput.swift`).

Controls, switches and the full history: . The pre-gamecore Swift
approximation (physics, generated tracks, made-up car data) was in `Legacy/`
(never compiled); it was deleted in batch 12 ( "App cleanup"; git history keeps it).

San Francisco Rush 2049 and all related assets are trademarks of their owners.
