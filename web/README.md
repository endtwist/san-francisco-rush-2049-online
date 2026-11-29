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
- **Input:**
  - the keyboard map of the Windows app (`Rush2049-Win/src/game.c`, through SDL's keyboard);
  - the first Gamepad API pad with the `standard` mapping (`shell/shell.js` → `HostGamepad`): A/B = A/B, triggers = gas/brake,
    LB/RB = L/R, Y = Z, X = C-left, right stick = C buttons, Start, D-pad, left stick = analog stick;
  - rumble through `vibrationActuator`.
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
  game/'s own Makefiles.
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
| `RUSH_FIXEDSTEP=1` | one field per display frame (reproducible runs) |
| `RUSH_SHOT=600:title.png,1500:race.png` | capture those display frames (downloaded; `window.rushShots` in automation) |
| `RUSH_WINDOW_SIZE=1500x940` | the drawing size (default 640x480) |
| `RUSH_BOOT_SCRIPT_LINES=300 1000 0 0 6` | a pad script (tools/playable/scripts format, lines separated by `;`) |
| `RUSH_AUTOGAS=1`, `RUSH_AUTOPILOT=1`, `RUSH_ONLINE=1`, `RUSH_UNLOCK_ALL=1`, `RUSH_PAK=none`, `RUSH_AUDIO=0` | as on the Windows app (a Controller Pak in port 1 is the default: START then opens the main menu, so the attract demo needs `RUSH_PAK=none`, as the scripted sessions run) |

Keys: arrows / WASD steer (gas and brake in a race), Return = START, X = A, Escape = B, Space / Z = Z, Q / E = L / R,
I J K L = C buttons.

Headless frames, using Chromium through Playwright (installed under `/tmp/online-tools/pw`, pinned to 1.49.1):

```sh
(cd /tmp/online-tools/pw && npm install playwright@1.49.1 && PLAYWRIGHT_BROWSERS_PATH=$PWD/browsers npx playwright install chromium)
node web/test/browser_capture.mjs --query 'RUSH_VENUE=track1&RUSH_AUTOGAS=1&RUSH_SHOT=1500:race.png' --out /tmp/shots
```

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
- `gcb_web_match_begin` starts the match;
- `gcb_web_snapshot_ranges` lists what a snapshot holds: the static data, less the view side, the host fiber and the adopted
  contexts' Asyncify buffers; then the sim zone, less the dead bytes of the suspended fibers' stacks;
- the 32-bit wrappers are published under web/online's names by `src/match_exports.js`.

The real-module test:

```sh
web/build.sh match
cd web/online && RUSH_MATCH_MODULE=../build/rush2049_match.mjs npm test -- real-match-module
```

## Cost (measured on this Mac)

| | |
|---|---|
| race.txt, 2400 fields, no drawing | native 1.0 s; Wasm in Node 1.5 s, including about 0.15 s of startup |
| Asyncify | instruments 6,305 functions (every function from which an indirect call or an os* call can reach a fiber switch). The match module is 6.09 MB with it and 3.02 MB without (gzip: 2.35 MB / 0.85 MB) |
| browser module | rush2049.wasm 7.2 MB (2.8 MB gzip), rush2049.js 0.5 MB, rush2049.data 21.8 MB (the resources) |
