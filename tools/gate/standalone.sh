#!/bin/bash
# tools/gate/standalone.sh — build + run tools/gate/standalone.c.
#   tools/gate/standalone.sh [--discover] [standalone args...]
# --discover links tools/playable/discover.c (development-only: unported calls run
# as ROM code in mipsi so the run continues past them and lists them).
# Build dir: $GC_BUILD_DIR (default /tmp/snapfree-build6). Resources: $RUSH_RESOURCES,
# else $GC_BUILD_DIR/resources.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
. "$ROOT/tools/refactor/tree.sh"   # GC_TREE -> GC (default game; a scratch copy: tools/refactor/tree.sh)
GCB="${GC_BUILD_DIR:-$(gc_tree_default /tmp/snapfree-build6)}"
OUT="$GCB/standalone"; mkdir -p "$OUT"
make -s -C "$GC_PROD" lib GC_BUILD_DIR="$GCB" >/dev/null
CF="-O2 -g -std=gnu11 -fwrapv -ffp-contract=off -fno-strict-aliasing -Wall -Wno-unused-function $GC_RT_IFLAGS -I$GC/core -I$GC/boot -I$GC"
B="$GC/boot"
SRCS="$B/boot_os.c $B/boot_pak.c $B/boot_pfs.c $B/boot_pfs_rom.c $B/boot_res.c $B/boot_spine.c $B/boot_inflate.c $B/boot_sched.c $B/boot_libultra.c $B/boot_vi.c $B/boot_gfx.c $B/boot_frontend.c $B/boot_menu.c $B/boot_players.c $B/boot_mode.c $B/boot_adapters.c $B/boot_online.c $B/online_link.c $B/online_demo.c $HERE/standalone.c"
LIBS="$GCB/ported/libgamecore_ported.a $GC/core/core.c $GC/core/test/rdram_mirror.c $GC/native/platform.c $GC/native/hw.c $GC/physics/pa_flag_reset.c $GC/physics/pa_input_smooth.c $GC/physics/pa_pre_sub.c -lz -lm -lpthread"
BIN="$OUT/standalone"; EXTRA=""
if [ "$1" = "--discover" ]; then shift; BIN="$OUT/standalone_discover"; EXTRA="$ROOT/tools/playable/discover.c $GC_RT/test/mipsi.c"; fi
NEED=0; [ -x "$BIN" ] || NEED=1
for s in $SRCS $EXTRA "$B/boot.h" "$GCB/ported/libgamecore_ported.a"; do [ "$s" -nt "$BIN" ] && NEED=1; done
[ $NEED = 1 ] && cc $CF -o "$BIN" $SRCS $EXTRA $LIBS
RES="${RUSH_RESOURCES:-$GCB/resources}"
grep -q 'consumed$' "$RES/data/MANIFEST.txt" 2>/dev/null || python3 "$ROOT/tools/playable/make_resources.py" "$RES" >&2
export PP_STUB_QUIET=1
exec "$BIN" --resources "$RES" "$@"
