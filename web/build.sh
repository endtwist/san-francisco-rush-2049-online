#!/bin/bash
# web/build.sh -- the WebAssembly builds of the game (Emscripten). Twin of Rush2049-Win/build.sh.
#
#   web/build.sh app        the browser module: game code + bridge (gcb.c) + web host (web/src) -> web/build/rush2049.{js,wasm}
#   web/build.sh runner     the headless runner (tools/playable/run.c) for Node -> web/build/run_bin.js (+ .wasm)
#   web/build.sh match      the online match module for Node, no renderer (web/online's real-module test) -> web/build/rush2049_match.mjs
#   web/build.sh page       the online page (web/online/src/browser, bundled with esbuild) -> web/build/online-page.js
#   web/build.sh all        everything: runner, app, match and page (default)
#   web/build.sh clean ...  drop web/build and the game intermediates first
#
# The game code is compiled in place by game/'s own Makefiles, as for the Mac and Windows apps, with the same semantic flags
# (-O2 -fwrapv -ffp-contract=off -fno-strict-aliasing: the Makefiles' own) and:
#   -sMEMORY64          the game's native structs are laid out for a 64-bit host (native_layout.c asserts every offset, LP64): the
#                       code is compiled for wasm64, and the link lowers it to wasm32 (-sMEMORY64=2), which every browser runs;
#   -DPLATFORM_FIBERS=1 the game's threads are fibers (game/native/fiber.h, fiber_emscripten.c on Asyncify): one Wasm instance on one
#                       thread, no SharedArrayBuffer; the whole machine is the Wasm memory (what rollback snapshots);
#   -sUSE_ZLIB=1        Emscripten's zlib port (the Mac links the system zlib, Windows builds it from source).
# Toolchain: emsdk with the version pinned below, installed under $EMSDK (default /tmp/online-tools/emsdk; web/README.md).
#   GC_BUILD_DIR  game intermediates (default web/.gcbuild-<tree>)    JOBS  parallel compiles (default 4)
set -euo pipefail
cd "$(dirname "$0")"
WEB="$(pwd)"
ROOT="$(cd .. && pwd)"
. "$ROOT/tools/refactor/tree.sh"
EMSDK_VERSION=7.0.0
EMSDK="${EMSDK:-/tmp/online-tools/emsdk}"
[ -f "$EMSDK/emsdk_env.sh" ] || { echo "error: no emsdk at $EMSDK (web/README.md: install emsdk $EMSDK_VERSION)"; exit 1; }
# shellcheck disable=SC1091
. "$EMSDK/emsdk_env.sh" >/dev/null 2>&1
v=$(emcc --version | head -1 | grep -oE '[0-9]+\.[0-9]+\.[0-9]+' | head -1)
[ "$v" = "$EMSDK_VERSION" ] || { echo "error: emcc $v, this build is pinned to $EMSDK_VERSION ($EMSDK/emsdk install $EMSDK_VERSION && activate)"; exit 1; }
J=${JOBS:-4}

what=all
for a in "$@"; do
  case "$a" in
    clean) rm -rf "$WEB/build" "${GC_BUILD_DIR:-$WEB/$(gc_tree_default .gcbuild)}" "$WEB/$(gc_tree_default .gamecore)";;
    app|runner|match|page|all) what=$a;;
    *) echo "usage: web/build.sh [clean] [app|runner|match|page|all]"; exit 2;;
  esac
done

export GC_BUILD_DIR="${GC_BUILD_DIR:-$WEB/$(gc_tree_default .gcbuild)}"
gc_tree_claim "$GC_BUILD_DIR"
OUT="$WEB/build"; mkdir -p "$OUT"
# the compile flags every game object gets on top of its Makefile's own (game/Makefile CFLAGS, game/runtime/Makefile PP_CFLAGS)
TARGET="-sMEMORY64 -sUSE_ZLIB=1 -DPLATFORM_FIBERS=1"
# clang 23 makes -Wincompatible-pointer-types an error by default (Rush2049-Win/scripts/build_gamecore.sh keeps it a warning too)
export CC="emcc $TARGET -Wno-error=incompatible-pointer-types" AR=emar NM=emnm
# the link: wasm64 lowered to wasm32, Asyncify for the fibers, a growable memory
LINK_COMMON="-sMEMORY64=2 -sUSE_ZLIB=1 -sASYNCIFY=1 -sASYNCIFY_STACK_SIZE=65536 -sSTACK_SIZE=8MB -sINITIAL_MEMORY=64MB -sALLOW_MEMORY_GROWTH=1"
LINK_COMMON="$LINK_COMMON -sMAXIMUM_MEMORY=1GB -sMALLOC=none ${WEB_LINK_OPT:--O3}"
# the allocator is the game's program heap (game/native/program_heap.c: malloc itself), not Emscripten's dlmalloc: deterministic
# addresses; the view zone (renderer, mixer, the page's buffers) first, then the sim zone (the game), whose memory grows only with its
# top (game/native/program_heap.c), so a rollback snapshot is the statics plus the sim zone up to its top.
# Sized from measured peaks (web/README.md "Memory"): the sim zone's top reached 40 MB in a race, the view zone's 14 MB; the sim zone
# may reach 256 MB (address space, used only as it grows), the view zone has 64 MB, all in memory from the start.
PROGRAM_HEAP="$GC/native/program_heap.c"
PROGRAM_HEAP_FLAGS="-DPROGRAM_HEAP_OVERRIDE=1 -DPROGRAM_SIM_ZONE_BYTES=((size_t)256<<20) -DPROGRAM_VIEW_ZONE_BYTES=((size_t)128<<20)"
# no host object below 64 KB of the linear memory: the game tells a small index from a pointer by that (game/native/index_union.h
# INDEX_WORDS), as on a 64-bit host where every object lies above 4 GB; the data, the stack and the heap all start above it
LINK_COMMON="$LINK_COMMON -sGLOBAL_BASE=65536"
# ASYNCIFY_ADVISE=1 (the environment): list the functions Asyncify instruments (web/README.md: the Asyncify cost)
[ "${ASYNCIFY_ADVISE:-0}" = 1 ] && LINK_COMMON="$LINK_COMMON -sASYNCIFY_ADVISE=1"
# WEB_PROFILING=1 (the environment): keep the function names in the module, so a fault's stack names the C functions
[ "${WEB_PROFILING:-0}" = 1 ] && LINK_COMMON="$LINK_COMMON --profiling-funcs"

echo "[web] emcc $v, game tree $GC_TREE_NAME, intermediates $GC_BUILD_DIR"

# The build id of the game's simulation: a hash of what the binaries are built from, taken BEFORE the build compiles anything, and
# written next to the product only once that product is linked:
#   - the content of every source file of the game code (game/, the bridge, web/src: tracked and untracked, not ignored), by path;
#   - the build's own scripts and flags (web/build.sh, Rush2049-Win/scripts/build_gamecore.sh, tools/refactor/tree.sh) and the
#     emcc version;
#   - the resources the build ships (a run's replay reads them).
# Same content, same id, whatever the commit; any change to them, another id. The app (build/build-id.json) and the match module
# (build/rush2049_match.build-id.json) each carry the id of the sources they were built from, so rebuilding one of them alone never
# makes the other claim sources it was not built from. A leaderboard run names the build that played it; the lobby's verifier
# (online/lib/server/run-verifier.ts) replays a run only on the same build, and a ghost races on the builds it re-validated on.
BUILD_ID_SOURCES="game Rush2049-Mac/Sources/GameCoreBridge web/src web/build.sh Rush2049-Win/scripts/build_gamecore.sh tools/refactor/tree.sh"
source_build_id() {
  {
    echo "emcc $(emcc --version 2>/dev/null | head -1)"
    # shellcheck disable=SC2086
    (cd "$ROOT" && if git rev-parse --git-dir >/dev/null 2>&1; then
       # the working tree's content of every file, hashed in one batch (git hash-object reads the files, not the index)
       git ls-files -co --exclude-standard -- $BUILD_ID_SOURCES | LC_ALL=C sort -u | while read -r f; do [ -f "$f" ] && echo "$f"; done > "$GC_BUILD_DIR/build-id.paths"
       paste -d ' ' "$GC_BUILD_DIR/build-id.paths" <(git hash-object --stdin-paths < "$GC_BUILD_DIR/build-id.paths")
     else
       find $BUILD_ID_SOURCES -type f | LC_ALL=C sort | while read -r f; do printf '%s %s\n' "$f" "$(shasum -a 256 < "$f" | cut -c1-64)"; done
     fi)
    (cd "$ROOT/Rush2049-Mac/Resources" && find data textures ui -type f 2>/dev/null | LC_ALL=C sort | while read -r f; do echo "$f"; done; \
      find data textures ui -type f -print0 2>/dev/null | LC_ALL=C sort -z | xargs -0 cat 2>/dev/null | shasum -a 256) || true
  } | shasum -a 256 | cut -c1-16
}
# the id of the sources this run of the script builds from (before any compile)
mkdir -p "$GC_BUILD_DIR"
BUILD_ID="$(source_build_id)"
# write_build_id FILE: the product just linked carries BUILD_ID
write_build_id() {
  printf '{"buildId":"%s"}\n' "$BUILD_ID" > "$OUT/$1"
  echo "[web] build id $BUILD_ID ($1)"
}

build_runner() {
  echo "[web] runner: game library (game/runtime/Makefile)"
  make -s -C "$GC_PROD" lib GC_BUILD_DIR="$GC_BUILD_DIR" CC="$CC" AR="$AR" -j"$J" >/dev/null 2>"$OUT/make_runner.log" \
    || { cat "$OUT/make_runner.log"; exit 1; }
  # the sources and flags of tools/playable/run (the native runner), plus the fiber backend
  local CF="-O2 -g -std=gnu11 -fwrapv -ffp-contract=off -fno-strict-aliasing -Wall -Wno-unused-function $GC_RT_IFLAGS -I$GC/core -I$GC/boot -I$GC -DGC_NATIVE=1"
  local S="$GC/boot"
  local SRCS="$S/boot_os.c $S/boot_pak.c $S/boot_pfs.c $S/boot_pfs_rom.c $S/boot_res.c $S/boot_spine.c $S/boot_inflate.c $S/boot_sched.c $S/boot_libultra.c $S/boot_vi.c $S/boot_gfx.c $S/boot_frontend.c $S/boot_menu.c $S/boot_players.c $S/boot_mode.c $S/boot_adapters.c $S/boot_online.c $S/online_link.c $S/online_demo.c"
  # the ONLINE screens' native development bridge (--online-lobby), as tools/playable/run builds it
  local GCB_SRC="$ROOT/Rush2049-Mac/Sources/GameCoreBridge"
  SRCS="$SRCS $GCB_SRC/online_lobby_client.c $GCB_SRC/gcb_online_lobby.c $GCB_SRC/gcb_online_handoff.c $ROOT/tools/playable/realtime_pace.c $ROOT/tools/playable/run.c"
  CF="$CF -I$GCB_SRC/include"
  $CC -O2 -std=gnu11 -I$GC $PROGRAM_HEAP_FLAGS -c "$PROGRAM_HEAP" -o "$OUT/program_heap_runner.o"
  local NATIVE_SRCS="$OUT/program_heap_runner.o $GC/native/platform.c $GC/native/hw.c $GC/native/fiber_emscripten.c $GC/runtime/pp_shadow.c $ROOT/tools/native/harness/n64_live_view.c $ROOT/tools/native/harness/n64_ser.c"
  echo "[web] runner: link -> build/run_bin.js"
  # Node runs it on the host file system (NODERAWFS): the same arguments and files as the native run_bin
  # shellcheck disable=SC2086
  # (wasm-ld resolves archives in command-line order, unlike ld64: every object goes before the library)
  # the game library after the ports: the frame dump (run.c --frame-dump-at) builds the frame with the render lane's rdl_* (rdl_interp,
  # rdl_mem, rdl_pack, rdl_driver*), which only libgamecore.a holds
  $CC $CF -o "$OUT/run_bin.js" $SRCS "$GC/core/core.c" "$GC/core/test/rdram_mirror.c" \
     "$GC/physics/pa_flag_reset.c" "$GC/physics/pa_input_smooth.c" "$GC/physics/pa_pre_sub.c" $NATIVE_SRCS "$GC_BUILD_DIR/ported/libgamecore_ported.a" \
     "$GC_BUILD_DIR/lib/libgamecore.a" $LINK_COMMON -sNODERAWFS=1 -sEXIT_RUNTIME=1 -sENVIRONMENT=node 2>"$OUT/link_runner.log" || { cat "$OUT/link_runner.log"; exit 1; }
  ls -l "$OUT/run_bin.wasm" | awk '{print "[web] runner: run_bin.wasm " $5 " bytes"}'
}

build_app() {
  echo "[web] app: game code (game/Makefile + game/runtime/Makefile, merged as the Mac and Windows apps do)"
  GAMECORE_OUT="$WEB/$(gc_tree_default .gamecore)" JOBS=$J bash "$ROOT/Rush2049-Win/scripts/build_gamecore.sh"
  local GCLIB="$WEB/$(gc_tree_default .gamecore)/libgamecore_app.a"
  local MAC="$ROOT/Rush2049-Mac/Sources" WIN="$ROOT/Rush2049-Win/src"
  local OBJ="$GC_BUILD_DIR/web-app"; rm -rf "$OBJ"; mkdir -p "$OBJ"
  # the bridge with the Mac GameCoreBridge target's flags (Rush2049-Win/build.sh CFLAGS_GCB); the host with the Windows app's
  local CFLAGS_GCB="-O2 -std=gnu11 -ffp-contract=off -fwrapv -fno-strict-aliasing -w -I$GC -I$GC/core -I$GC_RT -I$MAC/GameCoreBridge/include"
  local CFLAGS_APP="-O2 -std=gnu11 -Wall -Wno-unused-function -sUSE_SDL=2 -I$MAC/GameCoreBridge/include -I$WIN -I$GC"
  # "Unlock all" is on by default in the web app (every track, arena, car and part; Rush2049-Win/src/game.c unlock_all):
  # WEB_UNLOCK_ALL=0 (the environment) builds an app with it off by default. Page side only: the match instance never sets the option.
  CFLAGS_APP="$CFLAGS_APP -DRUSH_UNLOCK_ALL_DEFAULT=${WEB_UNLOCK_ALL:-1}"
  CFLAGS_APP="$CFLAGS_APP -DRUSH_TREES3D_DEFAULT=${WEB_TREES3D:-0}"
  # the game starts on its own title, past the MIDWAY legal screen (Rush2049-Win/src/game.c start_at_title): WEB_START_AT_TITLE=0 keeps it
  CFLAGS_APP="$CFLAGS_APP -DRUSH_START_AT_TITLE_DEFAULT=${WEB_START_AT_TITLE:-1}"
  echo "[web] app: bridge + host"
  for f in gcb gcb_match gcb_online_match gcb_online_handoff gcb_dev_camera; do   # the bridge, its online match calls, the screens' hand-over, review runs' camera
    $CC $CFLAGS_GCB -c "$MAC/GameCoreBridge/$f.c" -o "$OBJ/$f.o"
  done
  $CC -O2 -std=gnu11 -I$GC $PROGRAM_HEAP_FLAGS -c "$PROGRAM_HEAP" -o "$OBJ/program_heap.o"
  # the Windows host's renderer and game session, compiled in place (as Windows compiles gcb.c from the Mac tree); web/src: the rest
  local f
  for f in "$WIN"/gl.c "$WIN"/hle.c "$WIN"/hle_frame.c "$WIN"/hle_glyph.c "$WIN"/hle_render.c "$WIN"/hle_shaders.c "$WIN"/hle_tex.c "$WIN"/hle_mip.c "$WIN"/hle_glb.c "$WIN"/hle_models.c "$WIN"/hle_smooth.c "$WIN"/hle_widescreen.c "$WIN"/hle_backdrop.c "$WIN"/hle_reflect.c "$WIN"/hle_sky.c "$WIN"/hle_look.c "$WIN"/hle_forest.c "$WIN"/hle_forest_models.c "$WIN"/overlay.c "$WIN"/util.c "$WIN"/game.c \
           "$GC"/native/fiber_emscripten.c "$WEB"/src/*.c; do
    case "$f" in */web_match.c) continue;; esac
    $CC $CFLAGS_APP -c "$f" -o "$OBJ/$(basename "${f%.c}").o"
  done
  # the match glue reads the game's layout tables and heap records (its desync diagnosis): the bridge's include paths
  $CC $CFLAGS_GCB -Wall -Wno-unused-function -c "$WEB/src/web_match.c" -o "$OBJ/web_match.o"
  # zlib: the game has its own deflate with the names of zlib's internal trees.c functions (game/inflate: _tr_init, _tr_tally, ...); a
  # static libz.a defines them too, so zlib is built from the Emscripten port's source with those internal names renamed, as
  # Rush2049-Win/build.sh does (no public zlib.h function changes)
  local ZSRC="$EMSDK/upstream/emscripten/cache/ports/zlib/zlib-1.3.2" ZB="$GC_BUILD_DIR/zlib"
  if [ ! -f "$ZB/libz.a" ]; then
    echo "[web] app: zlib (renamed internals) -> $ZB/libz.a"
    mkdir -p "$ZB/obj"
    local ZRENAME="" sym
    for sym in _tr_init _tr_tally _tr_flush_block _tr_flush_bits _tr_align _tr_stored_block; do ZRENAME="$ZRENAME -D$sym=zlib$sym"; done
    for f in adler32 compress crc32 deflate gzclose gzlib gzread gzwrite infback inffast inflate inftrees trees uncompr zutil; do
      # shellcheck disable=SC2086
      emcc -sMEMORY64 -O2 $ZRENAME -I"$ZSRC" -c "$ZSRC/$f.c" -o "$ZB/obj/$f.o"
    done
    emar rcs "$ZB/libz.a" "$ZB"/obj/*.o
  fi
  echo "[web] app: resources bundle (Rush2049-Mac/Resources: data, textures, ui, models) -> build/rush2049.data"
  local RES="$ROOT/Rush2049-Mac/Resources"
  python3 "$EMSDK/upstream/emscripten/tools/file_packager.py" "$OUT/rush2049.data" --use-preload-cache --no-node \
    --preload "$RES/data@/res/data" --preload "$RES/textures@/res/textures" --preload "$RES/ui@/res/ui" \
    --preload "$RES/models@/res/models" \
    --js-output="$OUT/rush2049.data.js" >/dev/null
  # the remaster pack the repository ships (Rush2049-Mac/Resources/pack): its own bundle, mounted at /res/pack, where the host finds
  # it when the page installed no pack of its own (Rush2049-Win/src/util.c remaster_pack_dir); pack.json tells the page it is there
  local PACK_PRE=""
  rm -f "$OUT/rush2049_pack.data" "$OUT/rush2049_pack.data.js" "$OUT/pack.json"
  if [ -d "$RES/pack/textures" ] || [ -d "$RES/pack/models" ]; then
    echo "[web] app: remaster pack bundle (Rush2049-Mac/Resources/pack) -> build/rush2049_pack.data"
    python3 "$EMSDK/upstream/emscripten/tools/file_packager.py" "$OUT/rush2049_pack.data" --use-preload-cache --no-node \
      --preload "$RES/pack@/res/pack" --js-output="$OUT/rush2049_pack.data.js" >/dev/null
    PACK_PRE="--pre-js $OUT/rush2049_pack.data.js"
    python3 - "$RES/pack" "$OUT/pack.json" <<'PY'
import json, os, sys
root, out = sys.argv[1], sys.argv[2]
files = [os.path.join(d, f) for d, _, fs in os.walk(root) for f in fs]
tex = sum(1 for f in files if f.endswith('.png') and os.sep + 'textures' + os.sep in f and os.sep + 'models' + os.sep not in f)
glb = sum(1 for f in files if f.endswith('.glb'))
json.dump({'bundled': True, 'textures': tex, 'models': glb, 'bytes': sum(os.path.getsize(f) for f in files)}, open(out, 'w'))
PY
  fi
  echo "[web] app: link -> build/rush2049.{js,wasm}"
  local EXPORTS="_main,_web_frame,_web_set_gamepad,_web_audio_start,_web_audio_buffer_address,_web_audio_buffered,_web_audio_pull,_web_field,_web_pak_writes"
  EXPORTS="$EXPORTS,_web_match_frame,_web_input_flush,_web_set_high_quality,_web_render_car_bodies,_web_heap_zone,_web_online_publish,_web_online_take_action,_web_online_match_pending,_web_online_open_screens"
  EXPORTS="$EXPORTS,_web_records_publish,_web_records_take_action,_web_records_record_size,_web_records_where"
  EXPORTS="$EXPORTS,_web_online_screens_where,_web_online_your_place,_web_online_create_laps,_web_online_create_track,_web_online_create_max,_web_online_create_mode,_web_online_create_minutes,_web_online_car_row_kind,_web_online_car_team,_web_game_state,_web_instance_release,_web_capture_next,_web_match_set_present_tick,_web_view_frame_clock,$MATCH_EXPORTS,$ONLINE_MATCH_EXPORTS,_web_snapshot_exclude"
  # an online match split over a Worker that simulates and the page that draws (web/src/web_frame_transfer.c)
  EXPORTS="$EXPORTS,_web_sim_take_frame,_web_sim_frame_bytes,_web_sim_build_bench,_web_view_put_frame,_web_view_keep_texels,_web_view_take_frame,_web_frame_header_words,_web_view_build_settings,_web_sim_set_build_settings"
  EXPORTS="$EXPORTS,_web_track_paths_max_bytes,_web_sim_track_paths,_web_view_set_track_paths,_web_sim_paint_colors,_web_view_set_paint_colors"
  # MODULARIZE: one page runs several instances of the app (the ONLINE screens, then the match: web/online/src/browser/online-page.ts;
  # an online match simulates in a Worker, so the module runs in a worker environment too: sim-worker.ts),
  # each with its own memory, canvas and file system; the resources bundle's loader runs inside each (--pre-js).
  # The objects of the game go first and the host's after them, so the host's statics lie in few runs of the data segments; the link
  # map lists them (web/tools/host_statics.py -> rush2049.host_statics.json), and a match snapshot leaves them out.
  local SIM_OBJS="" HOST_OBJS="" o
  for o in "$OBJ"/*.o; do
    case "$(basename "$o")" in
      gcb.o|gcb_match.o|gcb_online_match.o|program_heap.o|fiber_emscripten.o) SIM_OBJS="$SIM_OBJS $o";;
      *) HOST_OBJS="$HOST_OBJS $o";;
    esac
  done
  # shellcheck disable=SC2086
  $CC -o "$OUT/rush2049.js" $SIM_OBJS "$GCLIB" $HOST_OBJS "$ZB/libz.a" ${LINK_COMMON/-sUSE_ZLIB=1/} -sUSE_SDL=2 -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -lidbfs.js -sFORCE_FILESYSTEM=1 \
     -sENVIRONMENT=web,worker -sMODULARIZE=1 -sEXPORT_NAME=createRush -sEXPORTED_FUNCTIONS="$EXPORTS" \
     -sEXPORTED_RUNTIME_METHODS=FS,ENV,IDBFS,UTF8ToString,HEAPF32,HEAPU8 \
     --pre-js "$OUT/rush2049.data.js" $PACK_PRE --js-library "$WEB/src/match_library.js" --post-js "$WEB/src/match_exports.js" \
     -Wl,-Map="$OUT/rush2049.map" 2>"$OUT/link_app.log" || { cat "$OUT/link_app.log"; exit 1; }
  python3 "$WEB/tools/host_statics.py" "$OUT/rush2049.map" "$OUT/rush2049.host_statics.json"
  # the page: its shell (shell.js), the site around the game (site.js, site.css), the controls glyphs (web/tools/input_prompts.py)
  # and the icon; the title art of the loading screen and the link preview are drawn from the pack (web/tools/title_art.py)
  cp "$WEB/shell/index.html" "$WEB/shell/shell.js" "$WEB/shell/audio-worklet.js" "$WEB/shell/site.js" "$WEB/shell/site.css" \
     "$WEB/shell/prompts.svg" "$WEB/shell/favicon.svg" "$WEB/shell/icon-180.png" "$OUT/"
  rm -f "$OUT/title.png" "$OUT/og.png" "$OUT/title.webp" "$OUT/og.jpg"
  if [ -n "$PACK_PRE" ]; then
    # title_art.py needs Pillow: the first python3 with it (or $PY3)
    local PYA="${PY3:-}" p
    if [ -z "$PYA" ]; then
      for p in python3 python3.13 /opt/homebrew/bin/python3.13 /opt/homebrew/bin/python3; do
        if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import PIL' 2>/dev/null; then PYA=$(command -v "$p"); break; fi
      done
    fi
    if [ -n "$PYA" ]; then "$PYA" "$WEB/tools/title_art.py" "$RES/pack" "$OUT"
    else echo "[web] app: warning: no python3 with Pillow (set PY3): no title art (title.webp, og.jpg)" >&2; fi
  fi
  write_build_id build-id.json
  build_page
  ls -l "$OUT/rush2049.wasm" | awk '{print "[web] app: rush2049.wasm " $5 " bytes"}'
  echo "[web] app: serve with web/serve.py, then open http://localhost:8049/"
}

# the online match's glue exports (web/src/web_match.c; web/src/match_exports.js publishes them under web/online's names)
MATCH_EXPORTS="_web_match_result,_web_match_begin,_web_match_advance,_web_match_rollback_to,_web_match_reset_to_start,_web_match_forget_shown,_web_match_state_hash"
MATCH_EXPORTS="$MATCH_EXPORTS,_web_match_simulated_tick,_web_match_over,_web_malloc,_web_free,_gcb_web_snapshot_ranges"
# the match from the ONLINE screens' request, and its results (web_match.c)
ONLINE_MATCH_EXPORTS="_web_match_begin_online,_web_match_results,_web_match_set_sound_rate,_web_online_record_size,_web_autopilot_stick,_web_match_frame_recording,_web_view_counts"
# desync diagnosis: the live hash, what the hash leaves out, what a byte of the state is (web_match.c)
ONLINE_MATCH_EXPORTS="$ONLINE_MATCH_EXPORTS,_web_match_live_hash,_web_hash_holes,_web_describe_address,_web_view_car_state,_web_car_body_state,_web_car_bodies,_web_frame_cars"
# leaderboard runs: the solo start, its result, the car's pose and the ghost car (web_match.c "leaderboard runs")
ONLINE_MATCH_EXPORTS="$ONLINE_MATCH_EXPORTS,_web_match_begin_solo,_web_solo_result,_web_car_pose,_web_ghost_set,_web_ghost_models_drawn,_web_solo_phase"
# the other players' names over their cars: the page's setting, the tags a view drew (web_match.c)
ONLINE_MATCH_EXPORTS="$ONLINE_MATCH_EXPORTS,_web_name_tags_set,_web_name_tags,_web_match_car_teams"
# a spectator: the memory for another machine's state, that state adopted, the watched car (web_match.c "a spectator")
ONLINE_MATCH_EXPORTS="$ONLINE_MATCH_EXPORTS,_web_match_reserve,_web_match_state_adopted,_web_set_view_car,_web_view_car_step,_web_spectate_info"

# the online page (web/online/src/browser): TypeScript bundled for the browser with web/online's esbuild -> build/online-page.js
build_page() {
  local ESBUILD="$WEB/online/node_modules/.bin/esbuild"
  if [ ! -x "$ESBUILD" ]; then
    # the page is part of the app (the ONLINE screens): install web/online's packages (package-lock.json) rather than ship without it
    echo "[web] page: installing web/online's packages (npm ci)"
    (cd "$WEB/online" && npm ci --no-audit --no-fund) || { echo "[web] page: error: npm ci in web/online failed: build/online-page.js not built" >&2; exit 1; }
    [ -x "$ESBUILD" ] || { echo "[web] page: error: no $ESBUILD after npm ci" >&2; exit 1; }
  fi
  "$ESBUILD" "$WEB/online/src/browser/online-page.ts" --bundle --format=esm --target=es2022 --sourcemap \
     --outfile="$OUT/online-page.js" --log-level=warning
  # the online race's simulation worker (sim-worker.ts): a classic worker, which loads rush2049.js with importScripts
  "$ESBUILD" "$WEB/online/src/browser/sim-worker.ts" --bundle --format=iife --target=es2022 --sourcemap \
     --outfile="$OUT/sim-worker.js" --log-level=warning
  echo "[web] page: build/online-page.js, build/sim-worker.js"
}

build_match() {
  echo "[web] match: game code + bridge + match glue (no renderer, no SDL) -> build/rush2049_match.mjs"
  GAMECORE_OUT="$WEB/$(gc_tree_default .gamecore)" JOBS=$J bash "$ROOT/Rush2049-Win/scripts/build_gamecore.sh" >/dev/null
  local GCLIB="$WEB/$(gc_tree_default .gamecore)/libgamecore_app.a" MAC="$ROOT/Rush2049-Mac/Sources"
  local OBJ="$GC_BUILD_DIR/web-match"; rm -rf "$OBJ"; mkdir -p "$OBJ"
  local CFLAGS_GCB="-O2 -std=gnu11 -ffp-contract=off -fwrapv -fno-strict-aliasing -w -I$GC -I$GC/core -I$GC_RT -I$MAC/GameCoreBridge/include"
  for f in gcb gcb_match gcb_online_match gcb_online_handoff; do   # the bridge, its online match calls and the screens' hand-over
    $CC $CFLAGS_GCB -c "$MAC/GameCoreBridge/$f.c" -o "$OBJ/$f.o"
  done
  $CC $CFLAGS_GCB -c "$WEB/src/web_match.c" -o "$OBJ/web_match.o"
  $CC -O2 -std=gnu11 -I$GC $PROGRAM_HEAP_FLAGS -c "$PROGRAM_HEAP" -o "$OBJ/program_heap.o"
  $CC -O2 -std=gnu11 -I$GC -c "$GC/native/fiber_emscripten.c" -o "$OBJ/fiber_emscripten.o"
  # shellcheck disable=SC2086
  $CC -o "$OUT/rush2049_match.mjs" "$OBJ"/*.o "$GCLIB" "$GC_BUILD_DIR/zlib/libz.a" ${LINK_COMMON/-sUSE_ZLIB=1/} \
     -sENVIRONMENT=node -sNODERAWFS=1 -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORTED_FUNCTIONS="$MATCH_EXPORTS,$ONLINE_MATCH_EXPORTS" \
     --js-library "$WEB/src/match_library.js" --post-js "$WEB/src/match_exports.js" 2>"$OUT/link_match.log" \
     || { cat "$OUT/link_match.log"; exit 1; }
  ls -l "$OUT/rush2049_match.wasm" | awk '{print "[web] match: rush2049_match.wasm " $5 " bytes"}'
  write_build_id rush2049_match.build-id.json
}

case "$what" in
  runner) build_runner;;
  app) build_app;;
  match) build_match;;
  page) build_page;;
  all) build_runner; build_app; build_match; build_page;;
esac
