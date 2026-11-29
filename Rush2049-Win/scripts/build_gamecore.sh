#!/bin/bash
# Rush2049-Win/scripts/build_gamecore.sh — Windows twin of
# Rush2049-Mac/scripts/build_gamecore.sh: ONE static library with all of
# the game code that the Windows app links. Sources are NOT copied into the
# app: they are compiled in place from ../game by game's own Makefiles (GNU
# make + llvm-mingw clang); this script only merges the resulting archives.
#
#   game/Makefile          -> libgamecore.a          (hand ports: core, physics,
#                                                      race, hud, input, track, ...)
#   game/runtime/Makefile  -> libgamecore_ported.a   (the game's functions, the native state and the runtime state
#                                                      pp_rt.c; no call registry: libgamecore_registry.a is test
#                                                      infrastructure and is not linked into the app)
#
# Output: Rush2049-Win/.gamecore-game/libgamecore_app.a (Rush2049-Win/build.sh links it), or $GAMECORE_OUT/libgamecore_app.a
# (web/build.sh builds the same archive with emcc).
# Intermediates: $GC_BUILD_DIR (default Rush2049-Win/.gcbuild-game).
# Tree: $GC_TREE (tools/refactor/tree.sh): game (default) or a path to a scratch copy; another tree builds
# into .gcbuild-<tree> and .gamecore-<tree>/ (Rush2049-Win/build.sh links from the same place).
# Needs on PATH: make, x86_64-w64-mingw32-clang, llvm-ar, llvm-nm (Rush2049-Win/build.sh sets that up).
set -euo pipefail
APP="$(cd "$(dirname "$0")/.." && pwd)"
ROOT="$(cd "$APP/.." && pwd)"
. "$ROOT/tools/refactor/tree.sh"
# native Windows tools (clang, make) need Windows-style paths, not /d/...
winpath() { (cd "$1" && { pwd -W 2>/dev/null || pwd; }); }   # Git Bash; other hosts: plain paths
GCW="$(winpath "$GC")"
GCW_PROD="$(winpath "$GC_PROD")"
# the runtime -I flags of tools/refactor/tree.sh (GC_RT_IFLAGS), with a Windows-style path
GCW_RT_IFLAGS="-I$(winpath "$GC_RT")${PP_TRACE:+ -DPP_TRACE=1}${PP_CALLREC:+ -DPP_CALLREC=1}"
mkdir -p "$APP/$(gc_tree_default .gcbuild)"
export GC_BUILD_DIR="${GC_BUILD_DIR:-$(winpath "$APP/$(gc_tree_default .gcbuild)")}"
gc_tree_claim "$GC_BUILD_DIR"
B="$GC_BUILD_DIR"
OUT="${GAMECORE_OUT:-$APP/$(gc_tree_default .gamecore)}"   # GAMECORE_OUT: another output folder (web/build.sh)
mkdir -p "$OUT" "$B/app"
J=${JOBS:-8}
CC="${CC:-x86_64-w64-mingw32-clang}"
AR="${AR:-llvm-ar}"
NM="${NM:-llvm-nm}"
# llvm-mingw's clang (23) makes -Wincompatible-pointer-types an error by default; the Mac's Apple clang (21) makes it a
# warning, which the game's -w flags hide. Keep it a warning here too, so both compilers build the same sources.
CC_GAME="$CC -Wno-error=incompatible-pointer-types"

echo "[gamecore] hand ports"
# game/Makefile does not track headers: an edited game/render header
# (rdl.h / rdl_internal.h change RdlFrame / RdlCtx layouts) must rebuild every
# render object, or stale objects with the old layout get linked
for h in "$GC"/render/*.h; do
  for o in "$B"/lib/obj/render/*.o; do [ -f "$o" ] && [ "$h" -nt "$o" ] && rm -f "$o"; done
done
# game units that run on the ported runtime include pp_rt.h: give libgamecore the runtime include dir (CSTD is the one
# Makefile variable that is appended to CFLAGS and may be set from here)
make -s -C "$GCW" BUILD="$B/lib" CC="$CC_GAME" AR="$AR" CSTD="-std=gnu11 $GCW_RT_IFLAGS" -j$J lib >/dev/null 2>"$B/app/make_lib.log" \
  || { cat "$B/app/make_lib.log"; exit 1; }
echo "[gamecore] wave 1 (ported)"
make -s -C "$GCW_PROD" CC="$CC_GAME" AR="$AR" -j$J lib >/dev/null 2>"$B/app/make_ported.log" \
  || { cat "$B/app/make_ported.log"; exit 1; }

X="$B/app/x"; rm -rf "$X"; mkdir -p "$X"
( cd "$X" && mkdir hand && cd hand && "$AR" x "$B/lib/libgamecore.a" )
( cd "$X" && mkdir w1 && cd w1 && "$AR" x "$B/ported/libgamecore_ported.a" )
# libgamecore_ported.a compiles hand-port sources that libgamecore.a compiles too (HAND_SRCS: race/sim_step.c,
# render/rdl_hud.c, ...): a libgamecore object whose global definitions are all defined by the ported archive is
# dropped (same source, one definition); a partial overlap is an error.
echo "[gamecore] sources in both archives"
HA="$X/handreg"; mkdir -p "$HA"
# COFF: const data is R (.rdata); weak definitions are W/V (not counted)
# (mingw COMDAT helpers .refptr.* / __real@ / __xmm@ are deduplicated by the linker: not definitions)
SYMF='NF>=3 && $2 ~ /^[TDSBCR]$/ && $3 !~ /^(\.refptr\.|__real@|__xmm@|__ymm@|\.rdata\$)/ {print $3}'
defs() { "$NM" -g --defined-only "$@" 2>/dev/null | awk "$SYMF" | sort -u; }
( cd "$X/w1" && ls *.o > ../w1.rsp && defs @../w1.rsp ) > "$HA/.defs"   # rsp: Windows command-line limit
for o in "$X"/hand/*.o; do
  mine=$(defs "$o"); [ -z "$mine" ] && continue
  both=$(comm -12 <(echo "$mine") "$HA/.defs")
  [ -z "$both" ] && continue
  if [ "$both" = "$mine" ]; then echo "[gamecore]   $(basename "$o") also in libgamecore_ported.a: dropped"; rm -f "$o"
  else echo "[gamecore] $(basename "$o") partly redefined by libgamecore_ported.a:"; echo "$both"; exit 1; fi
done
rm -f "$HA/.defs"; rmdir "$HA"
# archive members can share basenames across subdirs: prefix them
N="$B/app/objs"; rm -rf "$N"; mkdir -p "$N"
for d in "$X"/*/; do p=$(basename "$d"); for o in "$d"*.o; do cp "$o" "$N/${p}__$(basename "$o")"; done; done
# duplicate-symbol guard (would mean two implementations of one ROM function);
# checked BEFORE the app's archive is replaced, so a failed build keeps the old one
# (weak definitions are allowed)
DUP=$( (cd "$N" && ls *.o > ../objs.rsp && "$NM" -g --defined-only @../objs.rsp 2>/dev/null) | awk "$SYMF" | sort | uniq -d)
if [ -n "$DUP" ]; then echo "[gamecore] DUPLICATE SYMBOLS (archive not replaced):"; echo "$DUP"; exit 1; fi
rm -f "$OUT/libgamecore_app.a.tmp"
# response file: thousands of objects exceed the Windows command-line limit
( cd "$N" && ls *.o > ../objs.rsp && "$AR" rcs "$(winpath "$OUT")/libgamecore_app.a.tmp" @../objs.rsp )
mv -f "$OUT/libgamecore_app.a.tmp" "$OUT/libgamecore_app.a"
echo "[gamecore] $(ls "$N" | wc -l | tr -d ' ') objects -> $OUT/libgamecore_app.a"
