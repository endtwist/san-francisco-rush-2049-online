# San Francisco Rush 2049

A decompilation of San Francisco Rush 2049 for the Nintendo 64 (USA version) into C, with native apps
that run it on macOS and Windows.

Every function the game runs has been decompiled, 1,664 in all, and each one has been checked against
the original machine code. The apps boot the game from power-on and play all of it: the menus, single
race, practice, ghost races, circuits, stunt, obstacle courses and battle.

The repository includes the game data extracted from the cartridge (textures, models, audio and the
game's data files), so you don't need a ROM to build or play. It does not include the ROM itself or any
of the original compiled code.

## Screenshots

| | |
|---|---|
| ![A race start](screenshots/race-start.png) | ![Racing on a mirrored track](screenshots/race-mirror.png) |
| Race start | Racing on a mirrored track |
| ![The attract mode demo](screenshots/attract.png) | ![Four-player battle](screenshots/battle-4p.png) |
| Attract mode | Four-player battle |
| ![The start menu](screenshots/start-menu.png) | ![A crash on a track driven backward](screenshots/race-backward.png) |
| Start menu | A crash on a track driven backward |

The frames are rendered from the native build's own display lists at the N64's 640×480.

## The code

`game/` is the decompilation of the original game, one directory per part of the game (physics, race,
track, audio, render, frontend and so on). It is ordinary native C: the game's data lives in named C
structures and heap records, and no game code works with raw N64 addresses. It behaves exactly like the
cartridge code; [How it works](#how-it-works) explains how that is checked.

## Building

### macOS

You need macOS 13 or later and the Xcode command line tools.

```sh
cd Rush2049-Mac
./build.sh
```

### Windows

The Windows app is written in C with SDL2 and OpenGL 3.3. It can be cross-compiled from macOS with
llvm-mingw. See [Rush2049-Win/README.md](Rush2049-Win/README.md) for the toolchain and build steps. The
current version builds, but it has not yet been run on Windows.

## Playing

The game starts at the power-on screens, just like the cartridge. To skip straight into a race, set
`RUSH_VENUE` to a track name, for example `RUSH_VENUE=track1`.

| N64 control | Keyboard |
|---|---|
| Stick and D-pad | Arrow keys or WASD (gas and brake in a race) |
| A | X |
| B | Esc |
| Start | Return |
| Z | Space |
| L and R | Q and E |
| C buttons | I, J, K, L |

Gamepads work too, with every N64 button mapped. The full list is in
[Rush2049-Mac/README.md](Rush2049-Mac/README.md).

### Saves

Controller 1 has a Controller Pak, so records, ghosts and settings are saved like on the real console.
The pak is a 32 KB file in the app's data folder:

- macOS: `~/Library/Application Support/Rush2049/controller_pak_1.mpk`
- Windows: `%APPDATA%\Rush2049\Rush2049\controller_pak_1.mpk`

It uses the same format as mupen64plus `.mpk` files, so saves can be copied to and from that emulator.
`RUSH_PAK=1:rumble` swaps it for a Rumble Pak, and `RUSH_PAK=none` removes it.

### Extras

These are off by default because they aren't part of the original game:

- `RUSH_SHOW_EXIT_GAME=1` shows a hidden EXIT GAME item in the main menu.
- `RUSH_ONLINE=1` adds an ONLINE item to the main menu. In the native apps the screens run against a demo lobby; online play itself
  runs in the web build (below).
- "Unlock all" is on by default in the web build and the Mac app: all tracks, circuits, stunt arenas, OBSTACLE, battle arenas,
  cars and car parts (the CHEATS menu stays hidden). It switches on the game's own ALL CARS,
  ALL TRACKS and ALL PARTS cheats, and none of it is saved to the Controller Pak, so turning it off brings back your real
  progress. `RUSH_UNLOCK_ALL=0` turns it off (Mac: also `defaults write Rush2049 UnlockAll -bool NO`; web: `?RUSH_UNLOCK_ALL=0`,
  or a build made with `WEB_UNLOCK_ALL=0 web/build.sh`). On Windows it stays opt-in: `RUSH_UNLOCK_ALL=1`.

### High-resolution texture pack (from your own discs)

The N64 textures are small (most are 32x32 to 64x128 texels). The arcade and Dreamcast editions used the same art at a
higher resolution, so `tools/remaster/build_pack.sh` can build a pack of replacements on your machine from **your own disc
images**. Nothing derived from a disc is in this repository, and the pack must not be shared.

```sh
tools/remaster/build_pack.sh --arcade /path/to/sf2049te.chd --dc /path/to/dreamcast-discs [--out DIR]
RUSH_PACK="$HOME/Library/Application Support/Rush2049/Pack" Rush2049-Mac/.build/debug/Rush2049
```

- `--arcade` takes a MAME CHD of an arcade hard disk (the Tournament Edition matches best) and needs `chdman`. `--dc`
  takes a Dreamcast GD-ROM folder (`.gdi` and its tracks) or a folder of several; each level comes from the newest disc that
  has it. Either source is enough on its own, and both give the most coverage. The script needs `python3` with `numpy`,
  `Pillow` and `opencv-python`. The first run takes a few hours (about 2.5 on an M-series Mac); the matching is
  cached per venue, so later runs take minutes.
- The pack goes to `~/Library/Application Support/Rush2049/Pack` (macOS) or `~/.local/share/rush2049/pack`, or to
  `--out`. It is a folder of `textures/<KEY>.png` and `textures/aliases.json`, the same layout as
  `Rush2049-Mac/Resources/textures`; a key in the pack is drawn from the pack instead.
- A high-resolution copy of the title screen's picture (the whole 320 x 220 picture without PRESS START and the copyright
  line, at any multiple; your own copy, kept out of git in `remaster-art/title.jpg` or given with `--title FILE`) adds the
  title screen at 8x: `tools/remaster/title_hd.py` fits its framing to the N64 picture and cuts the title's strips from it
  into the pack's `local/textures/`, which the renderers search before the pack's own textures and which is not committed.
  `tools/remaster/menu_hd.py` does the same for the menus' art (`remaster-art/menu/`: the two backgrounds' strips and the menu
  pieces, each cut into the textures of its record at 8x).
  `tools/remaster/title_wide.py` then writes the title picture for wide windows (`local/wide/`): with the remaster look the
  game's title screen covers the window with it as the page's loading screen does (same framing at 16:9; wider windows keep the
  logo and the cars, the picture's sides extended).
  The web build draws the loading screen and the link preview from the same strips (`web/tools/title_art.py`).
- With the `potracer`, `fonttools` and `skia-pathops` Python packages, the pack's menu and HUD fonts are also constructed as
  vector outlines (`tools/remaster/font_vectors.py`, `type_design.py`: one stem width, concentric round corners, straight
  diagonals, fitted to the fonts' own glyphs and the game's metrics) into the pack's
  `local/fonts/<FONT>.otf`, and drawn again as multi-channel signed distance fields into `local/textures/`: the renderers
  then draw text sharp at any resolution, in the game's layout. Run it alone for the repository's pack:
  `tools/remaster/font_vectors.py` (writes `Rush2049-Mac/Resources/pack/local/`, not committed).
- It is off by default. Turn it on with `RUSH_PACK=<folder>` (Mac and Windows apps) or
  `defaults write Rush2049 Pack <folder>` (Mac). On the web page, **Choose folder…** under the game stores the pack in the
  browser (IndexedDB) and **Remove** takes it out. It only changes the drawing; the game runs the same with or without it.
- How it is made: every N64 texture is looked for in the arcade and Dreamcast textures, in all 8 orientations, as a
  whole image or as a part of one, at whole and fractional scales. A match needs a correlation of 0.9 or more and a mean
  colour error of 35 or less. Per texture the pack uses the match with the most texels. Textures with no match at a higher
  resolution keep the N64 art: foliage and sky that were redrawn for the N64, N64-only art, animated textures (signal
  lights and other flipbooks), and the matches listed in `tools/remaster/texpack/rejects.json`. A car takes its art from one
  Dreamcast car and one arcade car, and only in the N64 car's paint. `WORK/survey.md` lists the coverage per venue, and
  `WORK/review/*.png` shows each replacement next to the N64 texture.
- What you get from the Tournament Edition CHD and the Dreamcast discs: about 30% of each race track's textures at a higher
  resolution (355 textures across tracks, arenas and cars). The Dreamcast textures are the larger ones (up to 512x512). Cars
  gain little, because most of the Dreamcast and arcade car art is a different paint or design. Drawing cost: about 0.2 ms more
  per frame in the browser, and the same frame time in the Mac app.
- Car bodies (Mac app): with `--dc`, the pack also gets `models/`: the Dreamcast car bodies, recoloured at load time to the
  car's N64 paint (`tools/remaster/car_models.py`, `car_paint.py`; references/remaster-car-models.md). Eight cars ship this
  way (FORMULA 1, 8-BALL, ROCKET ZX, SUPER GT, BRUISER, LOCUST LX, GX-2, MINI XS); the other five keep the N64 body. Models
  are read and repainted on a background queue, and the pack's and the resources folder's PNGs are decoded on one as soon as
  the app starts, so a texture's first use only uploads. Measured with textures and car bodies (release app, track 1, 16
  cars, 80 s): no mid-race refresh over 8 ms of encode (encode p99 1.75 ms, max 5 ms; before, 12-48 ms refreshes as track
  sections came back into view), the first race frame 16 ms.

## Online play (web build)

This repository is the online version of the port: up to 16 players race, battle or play stunt and circuit series over WebRTC with
rollback, in a web browser (the game compiled to WebAssembly). Nothing is hosted yet: the lobby server and the web build both run on
your own machine. The web build ships the extracted game data, so it needs no ROM.

```sh
web/build.sh all                     # emsdk 7.0.0 under /tmp/online-tools/emsdk (web/README.md)
web/serve.py --port 8049 &           # the web build
CODE=$(node -e "console.log(require('crypto').randomBytes(24).toString('base64url'))")   # the local invite
(cd online && npm ci && ONLINE_ALLOWED_ORIGINS=http://localhost:8049 ONLINE_DEV_INVITE=$CODE npm run dev) &   # the lobby on :8787, in-memory store
open "http://localhost:8049/?RUSH_ONLINE_LOBBY=http://localhost:8787&RUSH_ICE=none&invite=$CODE"
```

Online play needs an invite link ([online/README.md](online/README.md) "Invites"): the page takes `invite=` once, the lobby keeps a
cookie for it, and the code leaves the address bar. Without `ONLINE_DEV_INVITE` the lobby picks a random code and prints its link.

Open the page in two or more browser windows: each one picks ONLINE, creates or browses a room, readies up and races. Each page
watches its own car. [web/README.md](web/README.md) explains the page, its settings and its tests; [online/README.md](online/README.md)
the lobby and the peer protocol; [plans/online.md](plans/online.md) the design.

Leaderboards: `open 'http://localhost:8049/?RUSH_LEADERBOARD=http://localhost:8787'`, with the lobby started with
`RUSH_MATCH_MODULE=../web/build/rush2049_match.mjs RUSH_RESOURCES=../Rush2049-Mac/Resources`. A single race, practice or stunt run is
played solo in the page; at its end the lobby replays its input log on the same build and posts it to the board of its track and
direction (race time and best lap) or arena (stunt score). Any board entry can be raced as a ghost: a second, hidden game instance
replays it beside your run and its car is drawn translucent in your view ([web/README.md](web/README.md) "Leaderboards").
The online page (`?RUSH_ONLINE_LOBBY=...`) also puts the boards in the game's own RECORDS screen: R on a record page shows the online
board of the track, and RACE GHOST on an entry races it from the game's menus. The run posts itself at its end, and the post-race
table shows the posting. After a deploy, `online/dev/revalidate-ghosts.ts` replays the kept runs on the new build, so ghosts that
still replay alike stay available.

What is verified, on this Mac (the numbers are in web/README.md):

- **Determinism across view seats.** Natively (`tools/rollback/rollback_test`), two runs that watch different seats keep equal sim
  hashes in race, circuit, battle and stunt, with 2 players and with 16 humans; so do runs whose view state is swapped or whose sound
  handles are scrambled before every field.
- **Native matches.** Two native peers play a lobby match through the protocol to its results (`cd online && npm run test:native`),
  in race, battle, stunt and a full circuit series.
- **In the browser.** Rollbacks leave the drawing and the sound unchanged (`web/test/rollback_browser.mjs`, 1, 2 and 4 players).
  2 and 4 pages finish a race in headless Chromium with equal hashes at every compared tick and equal results
  (`web/test/online_e2e.mjs`, on the GPU and on SwiftShader). The race also finishes when the host's tab closes or freezes (host
  migration). A forced desync goes back to the newest agreed tick and re-syncs.
- **Single player is unchanged.** The race, battle and stunt sessions hash the same, field by field, as the reference port.

## How it works

The game runs as native C. Its data lives in typed structures, and the game's heaps hold typed records
that keep the original's layout and sizes, so the game allocates, frees and fills them exactly as on the
console. Where the original reads past the end of an array, the native code reads the same bytes the
console would, through one mechanism (`ARRAY_AT`). The apps provide the hardware around the game: the
controller ports, the Controller Pak, the timers and threads, and the cartridge reads, which are served
from the extracted data files.

Graphics come from the display lists the game builds for the N64's graphics chip. Instead of emulating
that chip, the apps draw the display lists directly with Metal on macOS and OpenGL on Windows. Sound comes
from the game's own MusyX audio engine, decompiled along with everything else.

### How it is checked

The decompilation was first verified function by function: the original MIPS code ran in an interpreter
and the C version from the same starting state, and all of memory and the return value were compared.
The starting states are memory snapshots captured from the running game, plus variations that push the
code down paths the game rarely takes.

The native version is checked against that verified decompilation:

- **Scripted sessions.** 45 sessions (the menus, races, circuits, stunt, obstacle, battle, Controller Pak
  screens and more) play on both builds, and the watched game state matches field by field, every frame.
- **Whole state.** In 27 sessions the whole game state is compared every frame, word by word.
- **Graphics and sound.** Rendered frames are pixel-identical, and the audio is bit-exact.
- **Boot code.** The boot, scheduler and thread code is compared against the original ROM code, along
  with the decompressors and the C library routines.
- **Per function.** Each function is compared against the decompilation on recorded calls and on
  variations of them, with a written proof for any variation the game can never produce.

The native build follows the console where the earlier decompilation did not: the FPU flushes tiny
(denormal) results to zero, as the N64 does when the game sets that mode, and the PI access queue sits
where the ROM places it. These differences are listed in `tools/native/design_decisions.tsv`.

## Building an N64 ROM

Not possible yet. The C is kept compatible with the N64 (struct layouts match the original, there are no
byte-order assumptions, and pointers are 32-bit on the N64), but a working ROM needs three more pieces:

- **The N64 platform layer.** The apps run the game on a host layer: the operating-system functions on PC threads,
  a high-level renderer and an audio mixer. 47 functions from Nintendo's libultra (threads, message queues,
  timers, the video and controller managers) are replaced by host versions rather than ported; they are listed
  in `tools/native/nosrc_accounting.tsv`. An N64 build needs real versions back, either the original library
  code from the cartridge or an open library such as libdragon, behind an adapter.
- **The RSP microcode.** The N64's graphics and audio co-processor runs Nintendo's graphics microcode and the
  MusyX audio microcode. These are binary code from the original cartridge, not part of this repository; a build
  would take them from your own ROM.
- **A ROM build pipeline:** linking, the ROM header and boot code, and packing the game data into the cartridge
  image.

A ROM built this way would play the same game, but it would not be byte-identical to the original: it would be
compiled with a modern compiler instead of the original one, so its machine code and exact timing differ.

## Repository layout

| Path | Contents |
|---|---|
| `game/` | The decompilation, one directory per part of the game (physics, race, track, audio, render, frontend and so on), with its tests under `game/tests/`. |
| `Rush2049-Mac/` | The macOS app (Swift, Metal). `Resources/` holds the game data both apps read. |
| `Rush2049-Win/` | The Windows app (C, SDL2, OpenGL). |
| `online/` | The lobby server and the peer protocol for online play (TypeScript); runs locally (`npm run dev`). |
| `web/` | The WebAssembly build: the browser app, the online page (`web/online`) and its tests. |
| `tools/` | Data extraction, the decompilation and test tooling, and the refactoring tools. |
| `assets/` | Extracted models, textures and audio, including content cut from the final game and two unreleased courses from the arcade disks. |
| `references/` | What the game does and how its data is laid out: file and track formats, physics, AI, audio, unlocks, saves, cut content and the arcade and Dreamcast versions. |
| `plans/` | Current plans for the remaining work. |

## Running the tests

```sh
game/run_all.sh -j 5
```

This runs every test suite, five at a time. Some tests compare against memory snapshots captured from an
emulator. Those snapshots aren't in the repository, so without them those tests are skipped.

## Credits and legal

Much of the matched C in `game/` was translated from SFRush2049-decomp, a separate
byte-matching decompilation of the game.

This project is not affiliated with Midway, Atari Games or any other rights holder. San Francisco Rush
2049 is a trademark of its respective owners.
