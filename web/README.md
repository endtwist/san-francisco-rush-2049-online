# San Francisco Rush 2049 — web build

The game in a browser tab: the same game code as `Rush2049-Mac/` and `Rush2049-Win/`, compiled to WebAssembly with Emscripten.
It runs single player, and it is built so that rollback can be added: the game's threads are fibers, so the whole machine lives in
the Wasm linear memory.

- **The game boots from its own code** (power-on, start-up screens, title, the game's own menus), exactly as on the Mac and
  Windows hosts. `?RUSH_VENUE=track1&RUSH_CAR=2` is the developer quick start: the game's own menus are driven by pad presses
  (`gcb_boot_quickstart`) up to the race.
- **Threads are fibers.** The game's N64 threads run as fibers on the tab's one thread. The kernel's fiber mode is
  `game/native/platform.c` with `PLATFORM_FIBERS=1`; the Emscripten backend is `game/native/fiber_emscripten.c`, on Asyncify.
  This needs no SharedArrayBuffer, so no COOP/COEP headers.
- **Rendering:** the Windows host's HLE renderer (`Rush2049-Win/src/hle*.c`), compiled in place, on WebGL 2 / GLSL ES 3.00.
  GL_DEPTH_CLAMP comes from `EXT_depth_clamp` where the browser has it. Without it, the shaders clamp the depth themselves
  (`RUSH_DEPTH_CLAMP_IN_SHADER`).
- **Audio:** an AudioWorklet (`shell/audio-worklet.js`) plays what the page pulls from the MusyX mixer ring after every frame.
- **Input:** the player's controls (`online/src/browser/controls.ts`, bundled in `online-page.js`, which the page loads before the
  game starts): keys and "standard" Gamepad API pads to the N64 pad of each of the four console ports. The game's screens read them
  per field through `Module.webPadsPoll` / `webPad` (`Rush2049-Win/src/game.c` `page_pads_poll`); a race or a board run reads player
  1's through `LocalPad`. Without `online-page.js` the game keeps the Windows app's map (`game.c` `pad_poll`, SDL's keyboard, and the
  first pad through `web_set_gamepad`). The defaults are that map, bit for bit (`online/test/controls.test.ts`):
  - keys: arrows / WASD steer, up / W gas and down / S brake in a race (the D-pad outside one), X = A, Escape / Backspace = B,
    Space / Z = Z, Q / E (R) = L / R, I J K L = C buttons, Return = START;
  - gamepad: A/B = A/B, triggers = gas/brake, LB/RB = L/R, Y = Z, X = C-left, right stick = C buttons, Start, D-pad, left stick =
    analog stick;
  - players: the connected standard pads in index order are players 1-4 (ports 0-3); player 1 has the default keys, players 2-4 the
    keys bound to them on the CONTROLS screen;
  - rumble through `vibrationActuator` (the first pad).
  Remapping changes only how a device becomes a pad: the pad words the game, an online race and a recorded run see are the same
  format, so a run played with remapped keys records what the same presses record under the defaults.
- **Resources:** `Rush2049-Mac/Resources` (`data`, `textures`, `ui`), packed into `build/rush2049.data` by Emscripten's file
  packager. With `--use-preload-cache`, the bundle is fetched once and then read from IndexedDB. No ROM is involved.
- **Controller Pak:** `/pak` on IDBFS (IndexedDB). It is loaded before power-on and saved whenever the game writes the pak.

## Build

```sh
# toolchain (once): emsdk, pinned, outside the repo
git clone https://github.com/emscripten-core/emsdk.git /tmp/online-tools/emsdk
/tmp/online-tools/emsdk/emsdk install 7.0.0 && /tmp/online-tools/emsdk/emsdk activate 7.0.0

web/build.sh            # all: app, runner, match
web/build.sh app        # the browser module -> web/build/ (index.html, rush2049.{js,wasm,data,data.js}, shell.js, audio-worklet.js)
web/build.sh runner     # tools/playable/run.c for Node -> web/build/run_bin.js: the same arguments as the native run_bin
web/build.sh match      # the online match module for Node (no renderer) -> web/build/rush2049_match.mjs
```

`EMSDK` points at another emsdk; the build checks that the version is 7.0.0. `GC_BUILD_DIR` holds the intermediates (default
`web/.gcbuild-game`).

What the build does differently from the native builds, and why:
- **`-sMEMORY64`, lowered to wasm32 at the link (`-sMEMORY64=2`).** The native structs are laid out for a 64-bit host:
  `native_layout.c` asserts every offset, and 19,219 of those assertions fail on wasm32. The code is compiled LP64, as on
  the Mac, and the module is still wasm32, so it runs in every browser. One consequence: a C pointer, `size_t` or `long`
  crosses into JavaScript as a BigInt, so every export the page calls takes and returns 32-bit values only
  (`src/web_main.c`, `src/web_match.c`).
  (Emscripten 7.0.0 marks `MEMORY64=2` as deprecated.)
- The flags are the same semantic flags as the native builds: `-O2 -fwrapv -ffp-contract=off -fno-strict-aliasing`, from
  game/'s own Makefiles. The links run at `-O3` (`WEB_LINK_OPT`), so binaryen optimizes the module after Asyncify's
  instrumentation; the per-field state hashes are the same at `-O0` and `-O3`.
- **`-sMALLOC=none`.** malloc is the game's program heap (`game/native/program_heap.c`): a sim zone for the game, with a
  view zone above it for the renderer and the mixer. The page itself is a view pass throughout. The bridge's machine scope
  (`gcb_set_machine_scope`) puts the game's own allocations in the sim zone.
- **`-sGLOBAL_BASE=65536`.** No object lies in the first 64 KB, which the game uses to tell a small index from a pointer
  (`game/native/index_union.h`).
- **zlib** is built from the Emscripten port's source with zlib's internal `_tr_*` names renamed. The game has its own deflate
  with those names, so this follows `Rush2049-Win/build.sh`.

## Run

```sh
web/serve.py                    # http://localhost:8049/  (--isolate adds COOP/COEP; the fiber build does not need them)
```

Settings come from the URL query. They are the other hosts' environment variables:

| query | |
|---|---|
| *(none)* | the game's own power-on boot |
| `RUSH_VENUE=track1&RUSH_CAR=2` | quick start: the game's menus driven to that venue and car |
| `RUSH_PLAYERS=2` | with `RUSH_VENUE`: the quick start through PLAYERS = 2, a split-screen race (player 2 is the second gamepad) |
| `RUSH_FIXEDSTEP=1` | one field per display frame (reproducible runs) |
| `RUSH_SHOT=600:title.png,1500:race.png` | capture those display frames (downloaded; `window.rushShots` in automation) |
| `RUSH_WINDOW_SIZE=1500x940` | the drawing size (default 640x480) |
| `RUSH_BOOT_SCRIPT_LINES=300 1000 0 0 6` | a pad script (tools/playable/scripts format, lines separated by `;`) |
| `RUSH_AUTOGAS=1`, `RUSH_AUTOPILOT=1`, `RUSH_ONLINE=1`, `RUSH_PAK=none`, `RUSH_AUDIO=0` | as on the Windows app (a Controller Pak in port 1 is the default: START then opens the main menu, so the attract demo needs `RUSH_PAK=none`, as the scripted sessions run) |
| `RUSH_UNLOCK_ALL=0` | "Unlock all" off. It is on by default in the web app (`web/build.sh`: `WEB_UNLOCK_ALL=0` builds it off): every track, circuit, arena, OBSTACLE, car and car part (the CHEATS menu stays hidden); nothing is saved. The page turns it off through the file system (`/unlock/off`), like `RUSH_PACK=0`. The match instance never sets it: an online match or a leaderboard run starts the race directly with any track and car |
| `RUSH_START_AT_TITLE=0` | the MIDWAY legal screen at power-on. The web app skips it by default and starts on the game's own title (`web/build.sh`: `WEB_START_AT_TITLE=0` builds it off; never with `RUSH_VENUE` or a pad script, whose presses are timed from power-on). Check: `node web/test/title_start.mjs` |
| `dev=1` | the developer controls: the status line, the texture pack picker ("Choose folder…") and the High quality checkbox. Without it they are hidden |
| `RUSH_GATE=1` / `RUSH_GATE=0` | the start gate ("Press any key to start") shown / skipped. Default: shown, except under automation (`navigator.webdriver`), where it passes at once |
| `RUSH_PACK=0`, `RUSH_HQ=1` / `0` | the built-in remaster pack off; high quality on / off. They override the settings panel's Graphics choice (Enhanced: pack and high quality, the default; Original: neither) |

Keys (the defaults; the CONTROLS screen changes them): arrows / WASD steer (gas and brake in a race), Return = START, X = A,
Escape = B, Space / Z = Z, Q / E = L / R, I J K L = C buttons.

Headless frames, using Chromium through Playwright (installed under `/tmp/online-tools/pw`, pinned to 1.49.1):

```sh
(cd /tmp/online-tools/pw && npm install playwright@1.49.1 && PLAYWRIGHT_BROWSERS_PATH=$PWD/browsers npx playwright install chromium)
node web/test/browser_capture.mjs --query 'RUSH_VENUE=track1&RUSH_AUTOGAS=1&RUSH_SHOT=1500:race.png' --out /tmp/shots
```

## The page

`shell/index.html` is the whole page; the game's canvas fills the window. `shell/site.js` and `shell/site.css` are the site around
the game, with no game logic:
- **Loading screen:** the title screen's art (`title.webp`, 1600 x 1100, drawn from the pack's title strips by
  `tools/title_art.py` at build time, without what the game draws over it: the pack's `local/` strips when it has them, the
  high-resolution picture of `tools/remaster/title_hd.py`, else its own) and one progress bar
  over the module's code (`rush2049.wasm`, fetched and compiled once by the page for every instance) and the resources bundles
  (the file packager's `setStatus`).
- **Start gate:** "Press any key to start" once the first instance is ready, before its first frame. The key, click or gamepad
  button also starts the audio (the browsers' autoplay rule). `RushApp.userStarted` (`shell/shell.js`) is a promise of that
  moment.
- **Touch-only devices** get a note that the game needs a keyboard or a gamepad before anything downloads; "Continue anyway"
  or a connected gamepad goes on.
- **Settings** (the gear in the corner, shown while the pointer moves): Graphics (Enhanced / Original, kept in this browser,
  applied on restart), fullscreen, the controls, and **Customize**: the CONTROLS screen (`online/src/browser/controls-screen.ts`).
  P1-P4; click a key or button (or +), then press the new key, gamepad button or stick direction (Esc cancels); a key or button
  another control has is named, with Swap / Cancel; x removes one; up to four keys and four buttons per control; Reset to defaults
  per player. Kept in this browser (localStorage `rush2049-controls`; without storage, until the page closes, and the screen says
  so). The game gets the neutral pad while the screen is up. Check: `node web/test/controls_e2e.mjs`.
- **Controls help:** F1, and shown on its own for the first three visits; it shows player 1's current controls. The glyphs are Kenney's Input Prompts (CC0), in
  `shell/prompts.svg`, written by `tools/input_prompts.py` from the pack's zip.
- **Old invite links:** online play is public, so the page has no invite prompt; a link from the invite-only preview (`?invite=`,
  `#invite=`) opens the page, and the code is dropped from the address bar at once.
- `og.jpg` (the link preview, 1200 x 630: the same art, `tools/title_art.py`), `shell/favicon.svg` and `shell/icon-180.png` are served
  from the site's root
  (`online/scripts/stage_public.sh`).

## Determinism

The online peers are all Wasm, so they agree with each other by the Wasm spec. Wasm cannot flush denormals to zero, but the
game sets the FPU's flush-to-zero (FS) mode, so **the web build keeps denormals**. Its native twin is a runner built with
`-DFPU_KEEP_DENORMALS=1` (game/native/platform.c).

Measured with whole-state hashes per field (`--ram-hash --native-image`) on the 13 scripted sessions of
`tools/playable/scripts/*.txt`:
- Wasm against native with denormals kept: identical on every field of every session;
- native FZ on against FZ off: three sessions meet denormals, so their hashes differ:
  - attract: 441 fields from 1360;
  - cone_hit: 264 fields from 1628;
  - race: 216 fields from 1840.

  The other ten sessions are identical.

The one Wasm-only divergence found was in fiber stacks that were not 16-byte aligned. The compiler assumes a 16-aligned stack
pointer (`(frame + 976) | 12`), so stores landed 8 bytes off. `fiber_create` now aligns both halves of a fiber's stack.

## Online match (rollback)

`src/web_match.c` is the glue for `web/online`'s `WasmGameTimeline`:
- `gcb_web_match_begin` / `web_match_begin_online` start the match (the latter from the ONLINE screens' `OnlineMatch`, through
  `gcb_match_config_from_online`);
- `gcb_web_snapshot_ranges` lists what a snapshot holds: the static data, less the view side, the host fiber, the adopted
  contexts' Asyncify buffers and, in the browser app, the host's statics (below); then the sim zone, less the dead bytes of the
  suspended fibers' stacks;
- the state hash is computed in C (FNV-1a 64 in four lanes over those ranges, a word at a time), less what differs between peers
  that watch different seats (`hash_holes`): the view state (`gcb_view_state_regions`, re-read at every hash since some of it is in
  heap records that move) and every game thread's fiber stack, whole. A snapshot keeps both, and a restore writes them back;
- the 32-bit wrappers are published under web/online's names by `src/match_exports.js`.

**Each page watches its own seat.** `gcb_match_config_from_online` sets the view seat from `OnlineMatch.your_seat`
(`gcb_set_view_seat`): the cameras, HUD, radar marker and listener follow that seat's car, and the simulation never reads it. The
fiber stacks are out of the hash for the same reason natively (`tools/rollback/rb_snapshot.c` hashes no stack): a suspended thread's
frames hold the locals of the view passes that ran on it. Compared between two pages on seats 0 and 1 (`online_e2e.mjs --debug-tick 30
--debug-stacks 1`), 8 runs of 1-4 bytes differed, all in live frames (saved Wasm locals in the Asyncify buffers of two threads, and a
few C stack bytes of two), while the hash without them held for the whole race: Asyncify saves every local of an unwound frame,
including the dead ones the view passes left.

**Desync re-sync.** Every 30 ticks each peer votes its hash (online/lib/protocol/desync.ts). The hash ticks a page simulates on
canonical inputs are kept ticks of its snapshot ring (`OnlineMatchRun.keepTick`); a unanimous verdict that includes this peer for a
kept one makes it the agreed tick, and the ring keeps it and every kept tick after it (at most 1024 of them and 64 MB of undo log; past
that the agreed tick is given up). A peer found outside the majority restores the agreed tick as a rollback restores any kept tick
(`NetMatch` → `WasmGameTimeline.rewindToAgreed`) and re-simulates from there with the view off (the C side re-simulates every tick up
to the highest one it simulated, recording no frame and mixing no audio). It goes back to the match start only when no tick is agreed.
Every desync is logged and kept in the page's match log (`desyncs`): the tick, this peer's hash and the majority's, the tick it went
back to, the re-sync's ticks and time, its hash at the desync's tick after the re-simulation, and the first bytes that differed
between the state it had there (restored from the ring before the re-sync, for the pages that changed after the agreed tick) and the
re-simulated one, named by `web_describe_address` (heap record struct, element and member; layout root; fiber stack; or address).
`RUSH_TEST_DESYNC_TICK=T` flips one hashed byte of a heap record at the first canonical tick from T on (the forced-desync test).

The real-module test:

```sh
web/build.sh match
cd web/online && RUSH_MATCH_MODULE=../build/rush2049_match.mjs npm test -- real-match-module
```

### The browser app online (`?RUSH_ONLINE_LOBBY=<lobby url>`)

`shell.js` then loads `online-page.js` (`web/online/src/browser/online-page.ts`, bundled by `web/build.sh page` with web/online's
esbuild). The app is built with `MODULARIZE` (`createRush`), and the page runs two instances, one on screen at a time:
1. **the screens' instance**: the game's own boot with the ONLINE screens. Their host is the page's `LobbyScreensHost` over the lobby
   (`WasmScreensPort`: the `OnlineState` / `OnlineAction` records in the module's memory, `src/web_online.c`);
2. **as soon as the lobby's match request arrives**, a **match instance** is made on a hidden canvas (`RUSH_MATCH_INSTANCE=1`: no
   boot, no page settings in its environment, so it is the same on every peer). The page connects the WebRTC star, runs the
   canonical start and waits for the links while the screens count down; at the request's tick 0 (`startAt`) the match takes the
   screen and the `NetMatch` starts. (Started at the countdown's end instead, the peers began 2-3 s late: the host took the late
   seats over at tick 0 and the pages caught up hundreds of ticks at once.) Per display frame it calls
   `NetMatch.step` (the local pad: keyboard or gamepad, `browser/local-pad.ts`) and draws the latest frame (`web_match_frame`).
   Meanwhile the screens' instance waits, with its lobby session and its screens as they were;
3. the race is over at the first tick after which every human car has finished, once that tick is canonical
   (`OnlineMatchRun`). Its results (`gcb_match_results` at that tick) go to the lobby (MATCH_DONE) and to ONLINE RESULTS; the match
   instance is dropped (listeners, WebGL context), and the screens' instance carries on. While the page lingers after the end, the
   game's own post-race screens (the race or circuit results table, the stunt or battle GAME OVER: four players a page, the local
   game's rows) are not drawn: the view keeps the race's last frame until ONLINE RESULTS (`gcb.c` online_post_race_hidden, an online
   match only: `GcbMatchConfig.online`; counted as `postRaceHidden` in the match log, checked by `online_e2e.mjs`).

Page settings: `RUSH_ONLINE_NAME` (the session's first name), `RUSH_ICE=none` (host candidates only), `RUSH_NET_DELAY_MS`,
`RUSH_NET_JITTER_MS`, `RUSH_NET_LOSS` (a conditioned link, `LinkConditioner`: real rollbacks on localhost),
`RUSH_ONLINE_AUTOPILOT=1` (gas and the drone pilot's steering as the local pad), `RUSH_SNAPSHOT_EVERY=N` (keep every Nth tick
instead of the canonical frontier), `RUSH_MAX_TICKS_PER_FRAME` (default 8), `RUSH_MAX_TICKS_WITH_FRAME` (default 4).

**Rollback safety.** A snapshot leaves out every static of the host: SDL, the renderer, the game session, the page glue, the C
library, zlib. `web/tools/host_statics.py` lists them from the link map (`rush2049.map` -> `rush2049.host_statics.json`: every data
chunk that is not the game library's or one of the bridge's game objects, and all read-only data); the page hands the list to
`web_snapshot_exclude` before the match. `web/test/rollback_browser.mjs` checks it in the browser: a solo (or `--players 2`) race,
once without rollbacks and once rolled back 8 ticks every 7 ticks, must draw the same pixels after every tick, pull the same audio
stream and keep the same state hashes.

**Costs that shaped it.** A client runs at the rollback window, 10 ticks past the newest canonical tick, and re-simulates about 10
ticks at every canonical batch; a snapshot save compares the whole state (about 1.7 ms), and a tick that builds a frame costs several
ms. So:
- **Snapshots keep the canonical frontier** (`OnlineMatchRun.keepTick`): the newest canonical tick a step simulates, since every
  rollback is to a tick after it, and one tick in 12 between those (a long run of right predictions, a catch-up); 24 of them. A
  rollback goes back to the newest kept tick before its tick and runs the canonical ticks between again.
- **A rollback is spread over frames.** A host frame simulates at most 8 ticks (`NetMatch` `maxTicksPerStep`), re-simulated ones
  included; a step that reaches the session's target, and so builds the frame shown, at most 4 (`maxTicksWithFrame`); one that needs
  more stops two ticks short, and the next frame builds the frame. A step stopped short records no frame: the frame on screen stays.
  Both are per 60 Hz frame: at a lower frame rate they grow with the mean frame interval, up to 3 times.
- Of the ticks of one host frame, only the last two record a frame for the renderer (`gcb_set_frame_recording`).

The page log's `cost` (`all`, and `heavy`: the frames over 16.7 ms) says where the frames' work went: ticks, hash ticks, frame
recording ticks, saves, restores, the frames built and their build time (`builds`, `buildMs`: `gcb_view_counts`), the texture
cache's misses; and `ticksPerFrame`. `heavyFrames` lists the first 400 frames over 16.7 ms with their step's cost.
`online_e2e.mjs --profile 1 [--profile-s S]` saves every page's CPU profile (`<out>/page<i>.cpuprofile`).

**The frame.** The web build has one thread, so it builds each frame where the game starts its gfx task, in one pass over the live
state (`gcb_hle_set_build_on_record`; the native hosts record the pages there, then probe and build on another thread). Decoded
textures are kept across frames (`RdlParams.tex_cache`, game/render/rdl_tmem.c: keyed by the TMEM bytes and loads a tile samples,
compared in full; 16384 slots and a 16 MB arena (32 MB exhausted the view zone): a 4-page online race looks up about 600 tiles a frame and decodes about 11, with 3-4
starts over a race; 1024 slots and 8 MB decoded 139 a frame and started over every few seconds), and the page source indexes the
state by page for the pass (`gfx_page_index_begin`, game/native/page.c: the layout's items, and the heap's active records,
`heap_flushed_reads_begin`), so a page read walks only what reaches that page. The game starts a gfx
task every other field; the game's field itself costs about 0.6 ms (Node).

**End to end** (local only):

```sh
web/build.sh app                                                              # app + online-page.js
web/serve.py &
(cd online && ONLINE_ALLOWED_ORIGINS=http://localhost:8049 npm run dev) &        # online play is public: no invite
node web/test/online_e2e.mjs --pages 2 --out /tmp/online-e2e/run   # --delay 40 --jitter 30 --loss 0 --laps 1
# --gl metal: on the GPU (ANGLE/Metal) instead of SwiftShader; the report has startTimeline, zoneSamples and frame work percentiles
```

Other cases: `--close-page 0 --close-at 1500` (the host's tab closes; the lobby moves the host term and a drone takes the seat over),
`--stall-page 0 --stall-ms 3000` (the host's tab freezes), `--desync-page I --desync-at T` (a forced desync, above), `--race-shots
T1,T2` (frames of every page at those ticks), `--debug-tick T [--debug-stacks 1]` (where two pages' states differ, named), `--sound 1`
(a real AudioContext on every page instead of the sample hash: each page's output must not be silent mid-race), `--keys-page 1
--keys-at 600 --keys Enter,wait3000,Enter` (page 1 presses those keys mid-race; every page is screenshotted after each step). `--late-join-page 1`
(page 1 joins the room while page 0's first race runs: its lobby shows the race in progress with START RACE / READY off and sends no
lobby request; both race the next one), `--settings-mode battle --race-seconds 30` (the host changes MODE in ROOM SETTINGS from its room
lobby row; every page sees it, the race started is a battle), `--spectate-page 2 [--spectate-at 600]` (page 2 joins at tick 600 of the
race and watches it: below).

### Spectators (WATCH RACE)

A player who joins a room while its race runs can watch that race (`online/lib/protocol/spectate.ts`, protocol 3). The room lobby's
first row is then WATCH RACE, selected; staying in the lobby waits for the next race as before.
- **Catch-up by snapshot.** The page begins the match as every racer's machine did (the canonical start, on the host's seat, in a
  worker: `browser/sim-worker.ts` WatchCore, `spectator-run.ts`), runs the racers' renderer warm-up, and offers the timeline host a link
  of its own (`watch-link.ts`: one reliable, ordered data channel; StarTransport answers it as a spectator link). Its WATCH asks for a
  snapshot: the host (`spectator-service.ts`, in the worker or on the page, wherever its match runs) packs the state after the newest
  tick every peer's hash agreed on, as the 4 KB pieces where it differs from the start (`LinearMemorySnapshots.imageSinceStart`: the
  ring's newer undo applied to copies, the ring untouched), deflated (`spectate-snapshot.ts`), and streams every canonical tick after
  it. The spectator writes the pieces over its start (`SpectatorRun.adopt`, `gcb_match_state_adopted`); the state's own statics carry
  the simulated tick. Host statics and view regions stay each machine's own, as in a rollback.
- **Playback.** Canonical ticks only (no prediction, no rollback, no input, no hash vote), `PlaybackClock` 45 ticks (0.75 s) behind the
  newest one, up to 2x faster while it closes that gap after the snapshot; at most 8 ticks a step, the last two recording frames. The
  page draws with the race's view interpolation.
- **The view.** Left / right (arrows, A / D, Q / E; the pad's D-pad, shoulders, stick) watch the previous / next car of the race,
  drones too (`gcb_set_view_car`, `game/race/race_spectate.c`: the game's own viewed-car switch of view 0, the chase camera started
  afresh; the HUD follows the car; a drone's car shows no lap-time or coin panels). The banner: SPECTATING, the car's racer name
  ("AI DRIVER" for a drone), place and lap, in the HUD's small font. START / Escape: RESUME, SETTINGS, BACK TO LOBBY.
- **The end.** The race's end and results are found as a racer finds them; ONLINE RESULTS shows them, and nothing goes to the lobby.
  The player is in the room as any late joiner: READY for the next race.
- **Host changes.** When the link is quiet for 3 s the page asks the lobby for the host term: a new host gets an offer and the WATCH,
  which says where the spectator is (no new snapshot: every peer holds the whole canonical log); a race no longer running ends the
  watching with THE RACE IS OVER; 20 s with no host, LOST THE RACE. A tick that comes again with other inputs than one already played
  (a split's losing side) ends it with a message to watch again. Several spectators waiting together share one snapshot.
- **What must match.** The snapshot is a change of every racer's start, so the spectator's machine must be begun as theirs: the same
  allocations before the start (the game's start keeps addresses of the view memory, the sound side's buffers), the same instance kind (a
  worker; a page-simulated match, `RUSH_SIM_WORKER=0` or the e2e's sample capture, lays its view memory out otherwise). A resource the
  view asks for (the HUD's first text in a font) is loaded on the simulation's side (`memory/res_load.c`), so no simulation state
  points into one machine's view memory.

Measured (`online_e2e.mjs --spectate-page`, `--gl metal`, every page on this one Mac, localhost links): a snapshot of a state at tick
810-1650 is 1.47-1.65 MB of pieces (375-420 of the ~8,000 4 KB pieces of the state) and 0.49-0.57 MB deflated. The host builds it in
6-57 ms and deflates it in 17-100 ms on a quiet machine (288 and 764 ms once with other lanes' builds running); the spectator gets the first
piece 0.06-3.3 s after its WATCH (the host waits for its next agreed tick, and the rest is the machine's load), the whole of it 20-165 ms
later, inflates it in 3.5-17 ms and writes it in 2-25 ms. WATCH RACE to the first frame: 1.1-7.8 s (the canonical start and the warm-up,
0.2 s each on a quiet machine, then the link and the snapshot). The 2 racers + 1 spectator run: 481 hash ticks compared, the spectator's
142 of them, 0 mismatches, the same results and race end; a solo host + spectator: 155, 0 mismatches.

An online race never pauses. START is kept out of the match's inputs: the game's own pause menu stops the race for every seat and
gives its RESTART and QUIT to player 1. START or Escape opens the race menu on that page only (`web/online/src/browser/race-menu.ts`):
RESUME, SETTINGS, LEAVE RACE. The race goes on underneath, and that page's car gets the neutral pad while the menu is open. LEAVE RACE
asks first, then takes the page back to its room lobby. The others see the seat drop as they would a lost connection: a drone takes
the car over (a host that leaves hands over as a host that drops does), and the results list the seat as DNF, after every car that
finished (`web/online/src/left-seats.ts`). A seat taken over after a lost connection is listed as DNF the same way.

`web/test/human_e2e.mjs` plays the page's first minutes the way a person does: a click, then Return and the arrows,
with the page's defaults (a Controller Pak, real sound, the browsers' autoplay rule in force). Return on the MAIN MENU's ONLINE row
must open the ONLINE screens; one page creates a room, a second joins it from BROWSE ROOMS, and a third that never opened an invite
link creates a room of its own (online play is public). The first page's sound must start with its first click and not be silent.

Each page is its own browser context. The pages drive the ONLINE screens with keys (NAME, CREATE ROOM or BROWSE ROOMS, READY,
START RACE), race with the drone pilot over WebRTC with a 40 + 0..30 ms link, and must end at ONLINE RESULTS with the same results
and the same hash at every tick two pages both reported. The test writes `report.json` and the frames (lobby, mid-race, results).

## Leaderboards (`?RUSH_LEADERBOARD=<lobby url>`)

Solo runs for the lobby's boards (online/README.md "Leaderboards"), and ghosts to race. `shell.js` loads `online-page.js`, which runs
`web/online/src/browser/leaderboard-page.ts`: a panel under the canvas with the player's name, a board (top 10, the player's best and
rank, a GHOST button per entry) and a run's setup (car, paint; RACE, PRACTICE).

- **A run** is a match instance of one human seat from the board's direct start (`web_match_begin_solo`, `web/src/web_match.c`
  "leaderboard runs"; driven by `online/lib/leaderboards/solo-run.ts`): single race (6 cars: the player and 5 drones, the game's
  default laps, drones' difficulty and catch-up), practice (the game's PRACTICE, one car) or stunt (one car until the game's time
  limit); track 1-6 forward, mirrored or backward, or stunt arena 1-4. One tick per 60 Hz frame (at most 4 to catch up), the local pad
  (keyboard or gamepad, `local-pad.ts`). Every tick's pad goes into the run's input log.
- **At the end** of a race (the car finished) or a stunt (its time limit), the page submits the run: the log (run-length coded,
  deflated: `online/lib/leaderboards/input-log.ts`), seed, setup, the build id (`build/build-id.json`; the match module's is
  `build/rush2049_match.build-id.json`: a hash of the content of the game's sources, the build scripts, the emcc version and the
  resources, taken before the build compiles and written by each product's own link, `web/build.sh` `source_build_id`) and the claimed result (`web_solo_result`: the race time and best lap in ms, the stunt score). The
  lobby replays it and answers with the boards it reached. A practice run posts nothing: the game keeps no lap or race time in practice
  (`game/race/race.c`: game mode 1 counts no laps); practice is for racing a ghost alone on the track.
- **The name** and a random secret live in the browser's storage (`rush2049.leaderboards`, made on first use;
  `web/online/src/leaderboard-client.ts`). The lobby ties the name to the secret: another browser cannot post under it.
- **Ghosts (option A).** GHOST on a board entry downloads its run (setup and input log). RACE then plays the entry's board (its track,
  direction and mode) with the player's car, and a second, hidden instance of the app replays the entry's log from its own direct start
  and seed, in lockstep: before each of the player's ticks the ghost instance runs its tick (no frame recorded, no sound), and its car's
  pose (`web_car_pose`: the rotation and position of the car model's root node, what its own frame would draw) goes to the player's
  instance (`web_ghost_set`). The player's instance draws its own car model a second time at that pose, translucent: the game's GHOST
  RACE alpha (128) on the car's prim colour (`game/render/ghost_car.c`, called by `render_view` after the scene's root chain). The ghost
  has no collision, sound or AI and is not in the player's simulation or input log: drawing it touches only view state, and puts back
  every node it changes, so the sim hash of a run is the same with or without a ghost, and the lobby verifies the run from its own log. After the
  ghost's run ends, its car stays at its last pose. The ghost is drawn with the player's car model (the player's race loads no other car
  model), and only for entries valid on the page's build: the build that played the run, and every build the lobby's re-validation
  replayed its log on alike (`validBuilds`; online/README.md "Builds").

### The boards in the game's own records screens (`?RUSH_ONLINE_LOBBY=<lobby url>`)

The online page (`online-page.ts`) is also the host of the game's records screens (references/front-end-screens.md "online
records"; `game/frontend/records_link.h`, `records_online.c`). Its `RecordsHost` (`web/online/src/records-host.ts`) serves the
screens' instance over the same lobby's leaderboards:
- **RECORDS**, on the record pages: R switches between the Controller Pak's records and the online board of the selected track. The
  TRACK row steps over race tracks 1-6 and stunt arenas 1-4, the BOARD row over race time and best lap forward, mirrored and backward
  (a stunt arena's score). LOADING shows while the host fetches; then the top 10 in the game's fonts, the player's own row, best and
  rank. An entry whose run is not valid on this build reads NO GHOST.
- **RACE GHOST**: down to an entry, A, and A again (the board's foot says so: DOWN: PICK AN ENTRY TO RACE ITS GHOST; an empty board
  points at TIME TRIAL). The hand-off follows the ONLINE screens' match: the screens post
  `RECORDS_ACT_RACE_GHOST`, the host fetches the entry's run, and the screens' instance stops being stepped, its RECORDS screen as it
  was. A fresh match instance plays the board's direct start (`web/online/src/browser/solo-session.ts`, shared with the leaderboard
  page): the entry's car, a new seed, the player's pad, and the entry's log replayed by a hidden ghost instance (`records-run.ts`).
  The match instance has its own records port with `board_run` set.
- **Posting**: at the run's end the run is posted at once, its log up to the end. The screens show POSTING, then POSTED with the rank
  (NEW BEST) or NOT POSTED with the reason. Meanwhile the match instance plays on through the game's post-race screens, whose top-5
  table shows the posting, the online board and the player's line (R: the pak's table). When the game leaves them, the match instance
  goes and RECORDS carries on with the posting and the board fetched again. A run that did not finish posts nothing.
- **TIME TRIAL** (MAIN MENU, under ONLINE): the same board run, picked in its own screen (`game/boot/boot_online.c` SC_TRIAL):
  TRACK (TRACK 1-6, STUNT 1-4), DIRECTION (forward, mirror, backward; race tracks only), CAR (LEFT / RIGHT over the 13 cars, or A for
  the game's own car select), GHOST (the board's #1 by default, YOUR BEST, any top-10 entry whose ghost replays on this build, or
  NONE), START TRIAL. Under the rows: the ghost's name, time and rank, or NO ENTRIES ON THIS BOARD YET (no ghost to race: the run is a
  plain one, posted all the same), or the board's error (the run still starts, without a ghost). The screens post
  `RECORDS_ACT_TRIAL`; `RecordsHost` hands it to `BoardRuns.trial` (`records-run.ts`), which plays it as RACE GHOST does, its setup
  from the board. On a race track a trial is the player's car alone: the run's setup has `drones: false` (`web_match_begin_solo`'s
  SOLO_RACE_ALONE: the same race with one car, no drones), the lobby replays it so, and it posts to the track's boards. Posting needs no
  invite (the boards' writes are open to everyone, rate limited and verified). The posting carries the ghost's name and result (`RecordsPost.has_ghost`): the post-race table and TIME TRIAL show
  the run against it (GHOST <NAME> <TIME> - YOU BEAT IT BY / IT WON BY). The row is offered only while the host publishes `trials`
  (the online page; never the Mac app's demo host). Test: `web/test/trials_e2e.mjs`.
- **The player** is the page's stored identity (`rush2049.leaderboards`: the secret and name the leaderboard page uses too). The
  ONLINE screens start with its name, and their NAME entry renames the player on the boards.
- With no host installed (the plain game, the Mac and Windows apps) the records screens are the original ones; the single-player
  hashes equal main's.

Page settings for tests: `RUSH_ONLINE_AUTOPILOT=1` (the board run's car drives itself; the post-race screens are walked with A once the
posting is answered), `RUSH_LB_TICKS_PER_FRAME=N` (the board run's ticks per frame). `window.rushOnline.records()`, `.recordsWhere`
and `.boardRuns` are the state for tests.

```sh
# end to end from the game's menus (a fresh lobby each run: the names ALPHA and BRAVO are claimed by their browsers' secrets)
web/serve.py --port 8149 &
(cd online && RUSH_MATCH_MODULE=../web/build/rush2049_match.mjs RUSH_RESOURCES=../Rush2049-Mac/Resources \
   ONLINE_ALLOWED_ORIGINS=http://localhost:8149 PORT=8887 npm run dev) &
node web/test/records_e2e.mjs --url http://localhost:8149/ --lobby http://localhost:8887 --gl metal --out /tmp/records-e2e
# the ghost re-validation on real builds: A (this tree), B (the same game, another build id), C (a changed game constant)
cd online && RUSH_MATCH_MODULE=../web/build/rush2049_match.mjs RUSH_MATCH_MODULE_SAME=<B>/web/build/rush2049_match.mjs \
   RUSH_MATCH_MODULE_CHANGED=<C>/web/build/rush2049_match.mjs npx vitest run test/revalidate-real.test.ts
```

Page settings: `RUSH_LB_NAME` (a first name), `RUSH_LB_AUTOPILOT=1` (gas and the drone pilot's steering as the local pad: tests),
`RUSH_LB_TICKS_PER_FRAME=N` (N ticks a frame instead of the 60 Hz clock: a fast test run). `window.rushLeaderboard` is the page's state
and actions for tests.

Tests:

```sh
# the ghost's path and the unchanged sim hash, in Node (web/online)
cd web/online && RUSH_MATCH_MODULE=../build/rush2049_match.mjs RUSH_RESOURCES=../../Rush2049-Mac/Resources npm test -- leaderboard-ghost
# end to end: page A races and posts, page B cannot take A's name, races A's ghost (frames), posts; the ghost's path against A's run
web/serve.py --port 8149 &
(cd online && RUSH_MATCH_MODULE=../web/build/rush2049_match.mjs RUSH_RESOURCES=../Rush2049-Mac/Resources \
   ONLINE_ALLOWED_ORIGINS=http://localhost:8149 ONLINE_DEV_INVITE=$CODE PORT=8887 npm run dev) &   # $CODE: as above
node web/test/leaderboard_e2e.mjs --url http://localhost:8149/ --lobby http://localhost:8887 --invite $CODE --gl metal --baseline 1 --out /tmp/lb-e2e
```

## Verified

On this Mac (M3 Max), at the online/final branch (and again at online/p99):

| check | result |
|---|---|
| single player | the race, battle and stunt sessions (`tools/playable/scripts`, 2400 fields, `--ram-hash --native-image`) hash the same as main's runner on every field |
| view seats, natively (`tools/rollback/rollback_test`) | race, circuit, battle and stunt, 2 players (1200 / 900 fields) and 16 humans (600): two runs on different view seats, a run fed another seat's view state before every field, and runs with the sim's sound handles scrambled (random, unvoiced) keep the sim hashes of a plain run on every field (32 checks) |
| native matches (`cd online && npm run test:native`, `NATIVE_MATCH_MODE`) | race, battle, stunt, and a full circuit series of 8 races: two native peers through the protocol, equal hashes and results |
| unit tests | `online`: `npm test` (83), `npm run check`; `web/online`: vitest (52) and the real match module (2) |
| rollbacks in the browser (`rollback_browser.mjs`) | 1, 2 and 4 players: the same pixels after every tick, the same audio, the same hashes. The control run's pixels and sound (`<out>/control.json`) against main's build on the same inputs: the same at every tick, 1 and 4 players (online/p99); quick-start race captures (`browser_capture.mjs`, fields 300-2100) byte for byte main's |
| end to end (`online_e2e.mjs`) | 2 and 4 pages on Metal and on SwiftShader; the host's tab closed (a drone takes its seat, the host term moves); the host's tab frozen 3 s; a forced desync at 2 and 4 pages; 2 pages from the commands in the top-level README (ports 8049 and 8787): every one with equal hashes at every compared tick and equal results |
| each page its own car | the race frames of 2 and 4 pages: each page's own car, place and radar marker; a shot whose car was wrecked (`shotCar`: crash, wreck, camera 4) shows the wreck camera, as the original does |
| leaderboards (`online/test/leaderboards*.test.ts`, `web/online/test/leaderboard-*.test.ts`) | submissions accepted, and rejected with a changed time, an edited input or another build; board ordering; name ownership. With the real game: a played 3-minute race (11,216 ticks) accepted and verified in 3.5-4 s, rejected with its time 1 ms off, with a second of its input changed, on another build; a stunt run accepted on `stunt.a2` and rejected with its score 1 off; races on TRACK 2 backward and mirrored accepted on their own boards, the forward board left empty; a run's log replayed by a second instance follows the run's car pose on every one of 2,400 ticks, and a run with a ghost drawn keeps the sim hash of the same run without one at every hash tick |
| records screens (`records_link.h`, `records_online.c`) | single-player race, battle and stunt sessions hash the same as main's runner on all 2400 fields (`--ram-hash --native-image`); Mac app frames of RECORDS (menu, totals, laps pages) byte-identical to main's with no records host; with `RUSH_RECORDS_DEMO=1`: the hint, LOADING, a board, best lap, an entry and the RACE GHOST prompt. Unit tests: `records-layout` (every field against the C compiler), `records-host` (6 cases), `records-link-c` (the mailbox compiled and run) |
| records end to end (`web/test/records_e2e.mjs --gl metal`) | page A posts ALPHA's TRACK 1 run from the leaderboard page; page B, from power-on with keys: MAIN MENU, RECORDS, the record pages, R: ALPHA on the online board, the entry, RACE GHOST; the board run races the ghost (a translucent car 2 ahead, frame `ghost_race.png`), is posted by itself at its end (accepted), the post-race top-5 table shows POSTED with the rank and the board (`postrace_posted.png`), and RECORDS afterwards shows BRAVO on the board and the posting (`records_after.png`); the screens' canvas keeps its size. About 170 s |
| ghost re-validation (`online/test/revalidate*.test.ts`) | stand-in game: carry-over, a changed constant flags only the runs it changes (values and ranks kept), resumable one run a step, idempotent, token and rate limit. Real game: build B (same game, another id) carried a race and a stunt run over; build C (stunt trick 9 points 5 -> 6) carried the race over and flagged the stunt run (stored 105, replayed 126, same end tick 18421) |
| leaderboards end to end (`web/test/leaderboard_e2e.mjs --gl metal --baseline 1`) | page A races TRACK 1 and posts (3:04.398, best lap 1:00.053); page B cannot take A's name, races A's ghost in real time and posts (both runs replayed and accepted by the lobby); the ghost instance's car pose equals A's own run's on all 11,216 ticks; B's run without the ghost ends with the same result; frames: `ghost_250.png`, `ghost_600.png` (the ghost translucent beside B's car) |

## Memory

The program heap's zones are sized from measured peaks (a 1-lap race with two human seats): the sim zone's top reached 40 MB (the
match) and 22 MB (the screens), the view zone's 14 MB and 8 MB. The view zone (64 MB) lies first and is in memory from the start;
the sim zone (256 MB of addresses) comes last, and its memory grows only with its top (`game/native/program_heap.c`). An instance
starts at 128 MB of linear memory instead of 525 MB.

The view zone's last 256 KB are the C library's own arena (the environment and mmap's mappings, before main(): an instance's
environment differs between peers and must move no block). Measured after the merge of the frame-cost cuts, the texture pack and
the leaderboards (online/merge2): the view zone's top over whole races reached 40.3-42.5 MB in the match instances (2 and 4 pages on
Metal, SwiftShader, host close, host stall, forced desync; live peak 30.7-32.3 MB) and 23.6-25.8 MB in the screens instances, of
the 63.75 MB the blocks may use; a solo race with the full texture pack reached 33.5 MB (32.5 MB without it, `pack_browser.mjs`
reports it as `zonesMB`).

## Cost (measured on this Mac)

| | |
|---|---|
| race.txt, 2400 fields, no drawing | native 1.0 s; Wasm in Node 1.5 s, including about 0.15 s of startup |
| Asyncify | Asyncify's own scan instruments about 2,260 functions of the app (every function from which an indirect call can reach a fiber switch). A sound narrower scan (indirect calls only to the table's functions of the same Wasm type) still keeps 2,183 of 3,652, and the frame time did not change, so the build keeps Asyncify's scan |
| browser module | rush2049.wasm 4.9 MB (1.5 MB gzip) at -O3, rush2049.js 0.5 MB, rush2049.data 21.8 MB (the resources); match module 3.6 MB |
| frame time, single-player race (`web/test/frame_time.mjs`, ANGLE on Metal, M3 Max) | per display frame (60 Hz): mean 3.6 ms, p50 5.0-5.1, p95 6.8-7.1, p99 8.7-9.0, headless and headed (was mean 41.9, p95 59: the one-pass build, the texture cache, the page index, the -O3 link) |
| frame work with rollback (`web/test/online_e2e.mjs --gl metal`: every page on this one Mac, 40 + 0..30 ms link, each page on its own seat) | step + draw per display frame, p50 / p95 / p99, lane p99 against main d54e53e76 run alternately. Quiet (load 3.5-5.5, two runs each): 2 pages host 5.25 / 7.75-8 / 9.25 ms (main 6.5-6.75 / 12.25-12.5 / 14.75), client 5.75-6 / 9 / 10.75 (main 6.75 / 12.25-12.5 / 15); 4 pages host 5-5.25 / 7.5-7.75 / 8.75-9.25 (main 6-6.25 / 10.75-12 / 14.25-15), clients 6-6.25 / 8.5-8.75 / 10-10.5 (main 7.25-7.5 / 11.75-13.25 / 14.5-16). Loaded (load 14-40, other work on the Mac): 4 pages host 6-7.25 / 9.5-11.75 / 11.25-13.75 (main 8-8.75 / 16.75-19.5 / 21.25-24), clients 6.5-8.75 / 10.25-13.25 / 12.25-15.75 (main 9.5-10 / 17-18.75 / 21.25-23.5). The frames shown per tick are main's (0.30 on a 4-page client: the game starts a frame every other field, and a step stopped short builds none). What went: a frame's build 6.9 -> 3.6-3.9 ms mean (the texture cache's misses 139 -> 11 a build; the heap's active records by page; the host index kept across restores), a client's tick 1.04 -> 0.85 ms (the polygon test's zeroed allocation). Capping a step at 6 or 7 ticks cut the frames shown per tick from 0.30 to 0.21-0.24 (a visible stutter), so the cap stays 8 |
| agreed state | no copy: the hash ticks simulated on canonical inputs are kept ticks, and the ring keeps the agreed one and every kept tick after it (at most 1024 and 64 MB of undo log). Peaks: 4 pages SwiftShader (the slowest verdicts) 54-59 kept ticks, 34-38 MB of undo log, 126-128 MB held by the snapshots in all, renderer RSS 135-171 MB at the end; the host frozen 3 s (4 pages): 108 kept ticks and 66.6 MB on the frozen page, which gave its agreed tick up once (the bound), 32-34 and 18-19 MB on the others; renderer RSS 129-143 MB |
| forced desync (`online_e2e.mjs --laps 2 --desync-page 1 --desync-at 10000`, a 3.3-minute race, Metal) | one byte of a heap record flipped (ModelNode[0].matrix) at tick 10000; found at the hash tick 10020, back to agreed tick 9990, 60 ticks re-simulated with the view off in 100 ms, the hash then the majority's, the flipped byte named as the first difference |
| leaderboard verification (Node, the match module, no frame recorded) | a 3-minute race (11,216 ticks) 3.5-4 s: 0.34 ms a tick and 0.3 s for the direct start; a 5-minute stunt (18,760 ticks) 2.8 s; 5-minute races on TRACK 2 backward and mirrored (17,836 and 18,946 ticks) 5.7-8.7 s. With frame recording on, a tick costs 2.8 ms, so the verifier and the ghost instance record none |
| the ghost instance in the page (`leaderboard_e2e.mjs --gl metal --baseline 1`, page B, 12,358 display frames) | its tick and pose per display frame: mean 0.59 ms, p50 0.5, p95 1.2, p99 1.5, max 13.1. The player's run beside it (its ticks with the drone pilot's steering, and the drawing): mean 5.53, p50 4.0, p95 13.3, p99 16.6; the same run without a ghost: mean 5.65, p50 5.4, p95 13.0, p99 15.7. With the ghost a frame's work is about 14.5 ms at p95 and about 18 ms at p99: inside the 16.7 ms frame at p95, over it at p99. Note that this leaderboard run's own p95 (13 ms, 6 cars and the drone pilot's steering) is higher than the single-player p95 above (about 7 ms) |
| SwiftShader | the e2e tests' software GL: a page draws no frame for about 11 s after the match's tick 0 (the GPU process, not the page's step or draw: `report.startTimeline` of `web/test/online_e2e.mjs`). On ANGLE/Metal (`--gl metal`) there is no such gap |
