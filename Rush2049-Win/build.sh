#!/bin/bash
# Rush2049-Win/build.sh — Windows build (Git Bash on Windows, or cross-compiled
# from macOS / Linux with the same llvm-mingw toolchain). Twin of Rush2049-Mac/build.sh.
#
#   ./build.sh            the game code (../game, in place, its own Makefiles) + the app -> build-game/Rush2049.exe
#   ./build.sh release    -O2 app build (the game code is always -O2)
#   ./build.sh clean      drop build-game/, .gamecore-game/ and .gcbuild-game/ first
#
# Toolchain (portable, no install; defaults under $RUSH_TOOLS, default D:/Tools):
#   LLVM_MINGW  llvm-mingw (clang, lld, llvm-ar/nm, winpthreads), ucrt  https://github.com/mstorsjo/llvm-mingw
#   SDL2_DIR    SDL2 mingw dev package (x86_64-w64-mingw32/)            https://github.com/libsdl-org/SDL/releases (2.x)
#   ZLIB_DIR    zlib source tree (libz.a is built into build-game/zlib)  https://zlib.net
#   MAKE_DIR    GNU make for Windows (bin/make.exe)                      ezwinports make 4.4
#               (macOS / Linux host: the system make)
#   GC_BUILD_DIR  game intermediates (default Rush2049-Win/.gcbuild-game)
#   JOBS        parallel compiles (default 8)
set -euo pipefail
cd "$(dirname "$0")"
APP="$(pwd)"
ROOT="$(cd .. && pwd)"
# GC_TREE=game (default) | a path to a scratch copy: which tree is linked (tools/refactor/tree.sh)
. "$ROOT/tools/refactor/tree.sh"
GCLIB="$(gc_tree_default .gamecore)"
BD="$(gc_tree_default build)"     # build-<tree>/
J=${JOBS:-8}
# native Windows tools need Windows-style paths (Git Bash); other hosts: plain paths
winpath() { (cd "$1" && { pwd -W 2>/dev/null || pwd; }); }

T="${RUSH_TOOLS:-/d/Tools}"
LLVM_MINGW="${LLVM_MINGW:-$(ls -d "$T"/llvm-mingw-*-ucrt-* 2>/dev/null | tail -1)}"
SDL2_DIR="${SDL2_DIR:-$(ls -d "$T"/SDL2-2.* 2>/dev/null | tail -1)}"
ZLIB_DIR="${ZLIB_DIR:-$(ls -d "$T"/zlib-* 2>/dev/null | tail -1)}"
MAKE_DIR="${MAKE_DIR:-$T/make}"
for v in LLVM_MINGW SDL2_DIR ZLIB_DIR; do
  [ -n "${!v}" ] && [ -d "${!v}" ] || { echo "error: $v not found (set $v or RUSH_TOOLS)"; exit 1; }
done
export PATH="$LLVM_MINGW/bin:$MAKE_DIR/bin:$PATH"
command -v make >/dev/null || { echo "error: GNU make not found (set MAKE_DIR)"; exit 1; }
export CC=x86_64-w64-mingw32-clang AR=llvm-ar NM=llvm-nm
SDL_INC="$(winpath "$SDL2_DIR/x86_64-w64-mingw32/include/SDL2")"
SDL_LIB="$(winpath "$SDL2_DIR/x86_64-w64-mingw32/lib")"
ZW="$(winpath "$ZLIB_DIR")"
export CPATH="$ZW"            # game units that #include <zlib.h>

echo "========================================="
echo "San Francisco Rush 2049 - Windows build"
echo "========================================="
echo "clang:  $($CC --version | head -1)"
echo "SDL2:   $SDL2_DIR"
echo "zlib:   $ZLIB_DIR"

if [ "${1:-}" = "clean" ] || [ "${2:-}" = "clean" ]; then
  echo "Cleaning..."; rm -rf "$BD" "$(gc_tree_default .gcbuild)" "$GCLIB"
fi

# zlib: built from the source tree into build-<tree>/zlib (the source tree is not written to).
# The game has its own deflate (game/inflate: _tr_init, _tr_tally, ...), with the names of zlib's internal trees.c
# functions. A shared system zlib hides those (the Mac links libz.dylib); in a static libz.a they are global, so they are
# renamed here (zlib-internal names only: no public zlib.h function changes).
ZB="$BD/zlib"
ZRENAME=""
for s in _tr_init _tr_tally _tr_flush_block _tr_flush_bits _tr_align _tr_stored_block; do ZRENAME="$ZRENAME -D$s=zlib$s"; done
if [ ! -f "$ZB/libz.a" ]; then
  echo "Building zlib..."
  mkdir -p "$ZB/obj"
  for f in adler32 compress crc32 deflate gzclose gzlib gzread gzwrite infback inffast inflate inftrees trees uncompr zutil; do
    $CC -O2 $ZRENAME -I"$ZW" -c "$ZW/$f.c" -o "$ZB/obj/$f.o"
  done
  $AR rcs "$ZB/libz.a" "$ZB"/obj/*.o
fi
ZBW="$(winpath "$ZB")"

echo ""
echo "Building $GC_TREE_NAME -> $GCLIB/libgamecore_app.a ..."
JOBS=$J bash ./scripts/build_gamecore.sh

OPT="-O1 -g"
[ "${1:-}" = "release" ] && OPT="-O2"
GCW="$(winpath "$GC")"
GCW_RT="$(winpath "$GC_RT")"
MAC="$(winpath "$ROOT/Rush2049-Mac/Sources")"
mkdir -p "$BD/obj"
CFLAGS_APP="$OPT -std=gnu11 -Wall -Wno-unused-function -I$SDL_INC -I$MAC/GameCoreBridge/include"
# the bridge: the flags of the Mac app's GameCoreBridge target (Rush2049-Mac/Package.swift)
CFLAGS_GCB="-O2 -std=gnu11 -ffp-contract=off -fwrapv -fno-strict-aliasing -w -I$GCW -I$GCW/core -I$GCW_RT -I$MAC/GameCoreBridge/include"

echo "Building app..."
rm -f "$BD"/obj/*.o   # no stale objects of removed sources
# the bridge is compiled in place from the Mac app's sources; at most $J compiles at a time
fail=0
waitall() { for p in $(jobs -p); do wait "$p" || fail=1; done; }
for f in gcb gcb_match gcb_online_match gcb_online_handoff gcb_dev_camera; do   # the bridge, its online match calls, the screens' hand-over, review runs' camera
  $CC $CFLAGS_GCB -c "$MAC/GameCoreBridge/$f.c" -o "$BD/obj/$f.o" &
done
for f in src/*.c; do
  [ "$(jobs -p | wc -l)" -ge "$J" ] && waitall
  $CC $CFLAGS_APP -c "$f" -o "$BD/obj/$(basename "${f%.c}").o" &
done
waitall
[ $fail = 0 ] || { echo "compile failed"; exit 1; }

echo "Linking..."
$CC -o "$BD/Rush2049.exe" "$BD"/obj/*.o "$GCLIB/libgamecore_app.a" \
    -L"$SDL_LIB" -lmingw32 -lSDL2main -lSDL2 -L"$ZBW" -lz -lopengl32 \
    -static-libgcc -Wl,-Bstatic -lpthread -Wl,-Bdynamic -lm
cp -f "$SDL2_DIR/x86_64-w64-mingw32/bin/SDL2.dll" "$BD/"
# the C runtime pieces llvm-mingw links dynamically (libunwind / libc++ are not used by C code)
for d in libwinpthread-1.dll; do [ -f "$LLVM_MINGW/x86_64-w64-mingw32/bin/$d" ] && cp -f "$LLVM_MINGW/x86_64-w64-mingw32/bin/$d" "$BD/" || true; done

echo ""
echo "Build complete: Rush2049-Win/$BD/Rush2049.exe"
echo ""
echo "Run (resources are read from Rush2049-Mac/Resources, or \$RUSH_RESOURCES):"
echo "  $BD/Rush2049.exe                         # the game's own boot and menus (default)"
echo "  RUSH_VENUE=track2 $BD/Rush2049.exe       # developer quick start: the game's own menus driven to a venue"
