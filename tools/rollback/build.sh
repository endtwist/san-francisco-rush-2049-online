#!/bin/bash
# tools/rollback/build.sh — builds the rollback test programs on the app's bridge (Rush2049-Mac/Sources/GameCoreBridge/gcb.c) with the
# kernel in fiber mode (PLATFORM_FIBERS=1, game/native/fiber.h): the machine runs on the program's own thread and stops at every field.
#   tools/rollback/build.sh [PROGRAM.c ...]   (default: every tools/rollback/*.c with a main)
# Needs the app's game library (Rush2049-Mac/scripts/build_gamecore.sh, made by Rush2049-Mac/build.sh): Rush2049-Mac/.gamecore-game/libgamecore_app.a.
# Output: $ROLLBACK_OUT (default /tmp/online-rollback/bin)/<program>.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
GC="$ROOT/game"
LIB="$ROOT/Rush2049-Mac/.gamecore-game/libgamecore_app.a"
OUT="${ROLLBACK_OUT:-/tmp/online-rollback/bin}"
mkdir -p "$OUT"
[ -f "$LIB" ] || { echo "rollback/build: $LIB missing (run Rush2049-Mac/scripts/build_gamecore.sh)" >&2; exit 1; }
CF="-O2 -g -std=gnu11 -ffp-contract=off -fwrapv -fno-strict-aliasing -DPLATFORM_FIBERS=1 -DPROGRAM_HEAP_OVERRIDE=1 -DPROGRAM_HEAP_DEBUG=1 -DPROGRAM_HEAP_FIXED_BASE=0x600000000ull -I$GC -I$GC/core -I$GC/runtime -I$GC/boot -I$ROOT/Rush2049-Mac/Sources/GameCoreBridge/include -I$ROOT/Rush2049-Mac/Sources/GameCoreBridge"
# the bridge, the kernel in fiber mode, the context switch and the program heap (malloc / free over its two zones): the objects named here win over the library's threaded platform.o
COMMON="$ROOT/Rush2049-Mac/Sources/GameCoreBridge/gcb.c $ROOT/Rush2049-Mac/Sources/GameCoreBridge/gcb_match.c $ROOT/Rush2049-Mac/Sources/GameCoreBridge/gcb_online_match.c $ROOT/Rush2049-Mac/Sources/GameCoreBridge/gcb_online_handoff.c $GC/native/platform.c $GC/native/fiber_native.c $GC/native/program_heap.c"
for f in $HERE/rb_*.c; do [ -f "$f" ] && COMMON="$COMMON $f"; done
PROGS=("$@")
[ ${#PROGS[@]} -gt 0 ] || PROGS=($(grep -l '^int main' "$HERE"/*.c))
for p in "${PROGS[@]}"; do
  name=$(basename "$p" .c)
  cc $CF -w -o "$OUT/$name" "$p" $COMMON "$LIB" -lz -lm
  echo "$OUT/$name"
done
